#!/usr/bin/env python3
"""Select or validate a held-out calibration pool from Java rectangle CSVs."""
import argparse
import csv
from decimal import Decimal, InvalidOperation
import json
import math
from pathlib import Path
import re
import sys

from _data_common import output_file

FIELDS = ('query_id', 'xmin', 'ymin', 'xmax', 'ymax', 'source_geometry_id',
          'selectivity', 'k', 'mode')
NUMBER = re.compile(r'[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\Z')
CSV_FIELD = r'(?:"(?:[^"\r\n]|"")*"|[^,"\r\n]*)'
CSV_RECORD = re.compile(CSV_FIELD + r'(?:,' + CSV_FIELD + r')*\Z')


def positive_int(text):
    if not text.isascii() or not text.isdecimal() or not 0 < int(text) <= 2147483647:
        raise argparse.ArgumentTypeError('Expected an integer in [1,2147483647] (Java pool limit)')
    return int(text)


def selectivity(text):
    try:
        value = Decimal(text[:-1]) / 100 if text.endswith('%') else Decimal(text)
        if not value.is_finite() or not 0 < value <= 1:
            raise ValueError('Selectivity must lie in (0,1]')
        result = float(value)
        if result <= 0:
            raise ValueError('Selectivity underflows double representation')
        return result
    except (InvalidOperation, ValueError) as error:
        raise argparse.ArgumentTypeError(str(error))


def read_pool(path, expected_selectivity, object_count, require_canonical=False):
    rows, boxes, ids = [], [], set()
    # Match the preserved Java generator's double multiplication/ceil rule.
    expected_k = min(object_count, max(1, math.ceil(expected_selectivity * object_count)))
    with path.open(newline='', encoding='utf-8-sig') as stream:
        def records():
            for line_number, line in enumerate(stream, 1):
                # Python's strict CSV mode still allows bare quotes in an
                # unquoted field, unlike the evaluator's line-based parser.
                if not CSV_RECORD.fullmatch(line.rstrip('\r\n')):
                    raise ValueError('{}:{}: Invalid CSV quote syntax or multiline record'.format(path, line_number))
                yield line
        reader = csv.DictReader(records(), strict=True)
        fields = reader.fieldnames
        if not fields or len(set(fields)) != len(fields) or any(f not in fields for f in FIELDS):
            raise ValueError(str(path) + ': expected Java query CSV fields: ' + ','.join(FIELDS))
        if any(not f or '\n' in f or '\r' in f for f in fields):
            raise ValueError(str(path) + ': invalid/multiline column name')
        if require_canonical and fields[:len(FIELDS)] != list(FIELDS):
            raise ValueError(str(path) + ': direct evaluator input requires canonical Java column order')
        for row in reader:
            try:
                if None in row or any(v is None or not v.strip() for v in row.values()):
                    raise ValueError('Missing/extra CSV field')
                if any('\n' in value or '\r' in value for value in row.values()):
                    raise ValueError('Multiline CSV fields are unsupported by the C++ evaluator')
                if require_canonical and any(row[f] != row[f].strip() for f in FIELDS[:-1]):
                    raise ValueError('Direct evaluator numeric fields must have no surrounding whitespace')
                # C++ CSV parsing retains whitespace inside quoted cells. Normalize
                # scalar fields and reject Python-only numbers such as 1_000.
                for field in FIELDS[:-1]:
                    row[field] = row[field].strip()
                def integer(field):
                    value = row[field].strip()
                    if not value.isascii() or not value.isdecimal():
                        raise ValueError('Invalid nonnegative integer: ' + field)
                    result = int(value)
                    if result > 18446744073709551615:
                        raise ValueError('Integer exceeds uint64 range: ' + field)
                    return result
                query_id, source, k = integer('query_id'), integer('source_geometry_id'), integer('k')
                if query_id in ids:
                    raise ValueError('Duplicate query ID')
                ids.add(query_id)
                if source >= object_count:
                    raise ValueError('source_geometry_id outside object pool')
                if any(not NUMBER.fullmatch(row[f]) for f in FIELDS[1:5]):
                    raise ValueError('Invalid rectangle number')
                bounds = tuple(float(row[f]) for f in FIELDS[1:5])
                if any(Decimal(row[f]) != 0 and abs(value) < sys.float_info.min
                       for f, value in zip(FIELDS[1:5], bounds)):
                    raise ValueError('Coordinate underflows C++ normal double range')
                if not all(map(math.isfinite, bounds)) or bounds[0] >= bounds[2] or bounds[1] >= bounds[3]:
                    raise ValueError('Nonfinite/degenerate rectangle bounds')
                label = selectivity(row['selectivity'].strip())
                if not math.isclose(label, expected_selectivity, rel_tol=1e-12, abs_tol=0):
                    raise ValueError('Unexpected nominal selectivity label')
                if k != expected_k:
                    raise ValueError('Unexpected k (expected ' + str(expected_k) + ')')
                rows.append(row)
                boxes.append(bounds)
            except (ValueError, argparse.ArgumentTypeError) as error:
                raise ValueError('{}:{}: {}'.format(path, reader.line_num, error)) from error
    if not rows:
        raise ValueError(str(path) + ': empty query pool')
    return fields, rows, boxes


def require_count(name, boxes, count, unique=True):
    if len(boxes) != count:
        raise ValueError('{} has {} rows; expected exactly {}'.format(name, len(boxes), count))
    if unique and len(set(boxes)) != len(boxes):
        raise ValueError(name + ': duplicate query windows')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='command', required=True)
    for command in ('select', 'check'):
        sub = commands.add_parser(command)
        sub.add_argument('--evaluation', required=True, type=Path)
        sub.add_argument('--evaluation-count', required=True, type=positive_int)
        sub.add_argument('--object-count', required=True, type=positive_int)
        sub.add_argument('--selectivity', required=True, type=selectivity,
                         help='Nominal fraction (0.001) or percentage (0.1%%)')
        if command == 'select':
            sub.add_argument('--candidates', required=True, type=Path)
            sub.add_argument('--output', required=True, type=Path)
            sub.add_argument('--count', required=True, type=positive_int)
            sub.add_argument('--overwrite', action='store_true')
        else:
            sub.add_argument('--training', required=True, type=Path)
            sub.add_argument('--training-count', required=True, type=positive_int)
    args = parser.parse_args()
    try:
        _, _, evaluation = read_pool(args.evaluation, args.selectivity, args.object_count,
                                     require_canonical=True)
        require_count('Evaluation pool', evaluation, args.evaluation_count, unique=False)
        heldout = set(evaluation)
        if args.command == 'select':
            fields, rows, boxes = read_pool(args.candidates, args.selectivity, args.object_count)
            chosen, seen = [], set()
            excluded_evaluation = excluded_duplicates = 0
            for row, box in zip(rows, boxes):
                if box in heldout:
                    excluded_evaluation += 1
                elif box in seen:
                    excluded_duplicates += 1
                else:
                    seen.add(box)
                    if len(chosen) < args.count:
                        chosen.append(row.copy())
            if len(chosen) != args.count:
                raise ValueError('Only {} distinct held-out-safe windows; need {}'.format(len(chosen), args.count))
            for i, row in enumerate(chosen):
                row['query_id'] = str(i)
            with output_file(args.output, args.overwrite, (args.candidates, args.evaluation)) as stream:
                # The public evaluator consumes the first columns positionally.
                ordered_fields = list(FIELDS) + [field for field in fields if field not in FIELDS]
                writer = csv.DictWriter(stream, fieldnames=ordered_fields)
                writer.writeheader()
                writer.writerows(chosen)
            report = dict(selected_count=len(chosen), candidate_count=len(rows),
                          evaluation_count=len(evaluation), excluded_evaluation=excluded_evaluation,
                          excluded_duplicates=excluded_duplicates, output=str(args.output))
        else:
            _, _, training = read_pool(args.training, args.selectivity, args.object_count,
                                       require_canonical=True)
            require_count('Training pool', training, args.training_count)
            overlap = set(training) & heldout
            if overlap:
                raise ValueError('Calibration/evaluation share {} identical windows'.format(len(overlap)))
            report = dict(training_count=len(training), evaluation_count=len(evaluation), shared_windows=0)
        report.update(nominal_selectivity=args.selectivity, object_count=args.object_count,
                      evaluation_unique_windows=len(heldout))
        print(json.dumps(report, sort_keys=True))
    except (OSError, ValueError, csv.Error) as error:
        parser.exit(1, 'prepare_query_pool: {}\n'.format(error))


if __name__ == '__main__':
    main()
