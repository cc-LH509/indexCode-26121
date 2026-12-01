"""Public CLI contracts: leakage prevention, generated geometry, exact metrics."""
import argparse
import csv
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

PACKAGE = Path(__file__).resolve().parents[1]
BENCH = None
CHARACTERIZE = None
JAVA = JAVAC = JTS = None
FIELDS = 'query_id,xmin,ymin,xmax,ymax,source_geometry_id,selectivity,k,mode'


class DataToolsTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def run_cli(self, script, *args, ok=True):
        command = [sys.executable, str(PACKAGE / 'scripts' / script)]
        result = subprocess.run(command + list(map(str, args)), capture_output=True, text=True)
        self.assertEqual(result.returncode == 0, ok, result.stdout + result.stderr)
        return result

    def pool(self, name, rows):
        path = self.root / name
        path.write_text(FIELDS + '\n' + '\n'.join(rows) + '\n', encoding='utf-8')
        return path

    def setup_pools(self):
        evaluation = self.pool('evaluation.csv', [
            '50,0,0,1,1,0,0.25,2,jts_strtree_knn',
            '51,8,8,9,9,1,0.25,2,jts_strtree_knn'])
        candidates = self.pool('candidates.csv', [
            '70,-0.0,0.00,1e0,1,0,0.25000000000000000,2,jts_strtree_knn',
            '71,2,2,3,3,2,0.25,2,jts_strtree_knn',
            '72,2.0,2,3,3,2,0.25,2,jts_strtree_knn',
            '73,4,4,5,5,3,0.25,2,jts_strtree_knn'])
        return evaluation, candidates

    def select(self, evaluation, candidates, output, *extra, ok=True):
        return self.run_cli('prepare_query_pool.py', 'select', '--evaluation', evaluation,
            '--candidates', candidates, '--output', output, '--count', 2,
            '--evaluation-count', 2, '--selectivity', '25%', '--object-count', 8,
            *extra, ok=ok)

    def test_pool_excludes_equal_windows_and_preserves_metadata(self):
        evaluation, candidates = self.setup_pools()
        output = self.root / 'selected.csv'
        result = self.select(evaluation, candidates, output)
        with output.open() as stream:
            rows = list(csv.DictReader(stream))
        self.assertEqual([row['xmin'] for row in rows], ['2', '4'])
        self.assertEqual([row['query_id'] for row in rows], ['0', '1'])
        self.assertEqual([row['source_geometry_id'] for row in rows], ['2', '3'])
        self.assertEqual(json.loads(result.stdout)['selected_count'], 2)
        self.run_cli('prepare_query_pool.py', 'check', '--training', output,
            '--evaluation', evaluation, '--training-count', 2, '--evaluation-count', 2,
            '--selectivity', '.25', '--object-count', 8)

    def test_pool_rejects_invalid_labels_counts_and_late_rows_before_output(self):
        evaluation, candidates = self.setup_pools()
        original = candidates.read_text()
        bad_rows = [
            '74,5,5,6,6,4,0.5,2,jts_strtree_knn',
            '74,5,5,6,6,4,0.25,3,jts_strtree_knn',
            '74,5,5,6,6,8,0.25,2,jts_strtree_knn',
            '74,nan,5,6,6,4,0.25,2,jts_strtree_knn',
            '74,5,5,5,6,4,0.25,2,jts_strtree_knn',
            '73,5,5,6,6,4,0.25,2,jts_strtree_knn',
            '74,5,5,6,6,4,,2,jts_strtree_knn',
            '74,5,5,6,6,4,0.25,2,jts_strtree_knn,extra',
            '74,1_0,5,12,6,4,0.25,2,jts_strtree_knn',
            '74,1e-400,5,6,6,4,0.25,2,jts_strtree_knn',
            '74,1e-310,5,6,6,4,0.25,2,jts_strtree_knn',
        ]
        for bad in bad_rows:
            with self.subTest(bad=bad):
                candidates.write_text(original + bad + '\n')
                output = self.root / 'invalid.csv'
                self.select(evaluation, candidates, output, ok=False)
                self.assertFalse(output.exists())
        candidates.write_text(original)
        evaluation.write_text(evaluation.read_text().splitlines()[0] + '\n' +
                              evaluation.read_text().splitlines()[1] + '\n')
        self.select(evaluation, candidates, self.root / 'short.csv', ok=False)

    def test_evaluation_may_repeat_windows_but_training_is_distinct(self):
        evaluation, candidates = self.setup_pools()
        evaluation.write_text(FIELDS + '\n50,0,0,1,1,0,0.25,2,jts_strtree_knn\n'
                              '51,0.0,0,1,1,0,0.25,2,jts_strtree_knn\n')
        self.select(evaluation, candidates, self.root / 'training.csv')

    def test_selected_numeric_fields_are_compatible_with_cpp_loader(self):
        evaluation, candidates = self.setup_pools()
        candidates.write_text(FIELDS + '\n71," 2 ",2,3,3," 2 ",0.25,2,jts_strtree_knn\n'
                              '73,4,4,5,5,3,0.25,2,jts_strtree_knn\n')
        output = self.root / 'training.csv'
        self.select(evaluation, candidates, output)
        with output.open() as stream:
            first = next(csv.DictReader(stream))
        self.assertEqual(first['xmin'], '2')
        self.assertEqual(first['source_geometry_id'], '2')

    def test_selected_columns_follow_cpp_positional_schema(self):
        evaluation, candidates = self.setup_pools()
        candidates.write_text('source_geometry_id,query_id,ymin,xmin,ymax,xmax,selectivity,k,mode,note\n'
                              '2,71,4,2,5,3,0.25,2,jts_strtree_knn,first\n'
                              '3,73,6,4,7,5,0.25,2,jts_strtree_knn,second\n')
        output = self.root / 'training.csv'
        self.select(evaluation, candidates, output)
        with output.open() as stream:
            rows = list(csv.reader(stream))
        self.assertEqual(rows[0], FIELDS.split(',') + ['note'])
        self.assertEqual(rows[1][:6], ['0', '2', '4', '3', '5', '2'])
        self.assertEqual(rows[1][-1], 'first')
        if BENCH:
            result = subprocess.run([BENCH, '--data_file', str(PACKAGE / 'examples/input/objects.wkt'),
                '--query_file', str(evaluation), '--partition_training_query_file', str(output),
                '--output_prefix', str(self.root / 'canonical')], text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_direct_input_pools_must_be_cpp_compatible(self):
        evaluation, candidates = self.setup_pools()
        original = evaluation.read_text()
        bad_inputs = [
            original.replace('query_id,xmin', 'xmin,query_id', 1),
            original.replace('50,0,0,1,1', '50," 0 ",0,1,1', 1),
        ]
        for bad in bad_inputs:
            with self.subTest(bad=bad):
                evaluation.write_text(bad)
                self.select(evaluation, candidates, self.root / 'bad.csv', ok=False)
        evaluation.write_text(original)
        output = self.root / 'training.csv'
        self.select(evaluation, candidates, output)
        output.write_text(output.read_text().replace('query_id,xmin', 'xmin,query_id', 1))
        self.run_cli('prepare_query_pool.py', 'check', '--training', output,
            '--evaluation', evaluation, '--training-count', 2, '--evaluation-count', 2,
            '--selectivity', '.25', '--object-count', 8, ok=False)

    def test_pool_rejects_multiline_fields(self):
        evaluation, candidates = self.setup_pools()
        candidates.write_text(FIELDS + ',note\n71,2,2,3,3,2,0.25,2,jts_strtree_knn,"multi\nline"\n'
                              '73,4,4,5,5,3,0.25,2,jts_strtree_knn,ok\n')
        output = self.root / 'training.csv'
        self.select(evaluation, candidates, output, ok=False)
        self.assertFalse(output.exists())

    def test_pool_rejects_quotes_inside_unquoted_cells(self):
        evaluation, candidates = self.setup_pools()
        evaluation.write_text(evaluation.read_text().replace('jts_strtree_knn', 'jts"bad', 1))
        self.select(evaluation, candidates, self.root / 'bad.csv', ok=False)
        self.assertFalse((self.root / 'bad.csv').exists())

    def test_pool_rejects_insufficient_and_overlapping_sets_and_aliases(self):
        evaluation, candidates = self.setup_pools()
        output = self.root / 'selected.csv'
        self.select(evaluation, candidates, output)
        before = output.read_bytes()
        self.select(evaluation, candidates, output, ok=False)
        self.assertEqual(output.read_bytes(), before)
        candidates.write_text(candidates.read_text().splitlines()[0] + '\n' +
                              candidates.read_text().splitlines()[1] + '\n')
        self.select(evaluation, candidates, output, '--overwrite', ok=False)
        self.assertEqual(output.read_bytes(), before)
        alias = self.root / 'alias.csv'
        os.link(evaluation, alias)
        before_eval = evaluation.read_bytes()
        self.select(evaluation, output, alias, '--overwrite', ok=False)
        self.assertEqual(evaluation.read_bytes(), before_eval)
        self.run_cli('prepare_query_pool.py', 'check', '--training', evaluation,
            '--evaluation', evaluation, '--training-count', 2, '--evaluation-count', 2,
            '--selectivity', '.25', '--object-count', 8, ok=False)

    def generate(self, dist, path, *args, ok=True):
        return self.run_cli('generate_synthetic.py', '--dist', dist, '--num', 64,
            '--seed', 42, '--output_file', path, *args, ok=ok)

    def rectangles(self, path):
        boxes = []
        for line in path.read_text().splitlines():
            self.assertTrue(line.startswith('POLYGON (('))
            pairs = [tuple(map(float, point.split())) for point in line[10:-2].split(',')]
            self.assertEqual(len(pairs), 5)
            self.assertEqual(pairs[0], pairs[-1])
            xs, ys = zip(*pairs)
            x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
            self.assertLess(x0, x1)
            self.assertLess(y0, y1)
            self.assertTrue(-180 <= x0 < x1 <= 180 and -90 <= y0 < y1 <= 90)
            boxes.append((x0, y0, x1, y1))
        self.assertEqual(len(boxes), 64)
        return boxes

    def test_generator_distributions_seed_and_geometry(self):
        for dist in ('uniform', 'diagonal', 'mixed_fat'):
            first, second = self.root / (dist + '.wkt'), self.root / (dist + '_repeat.wkt')
            extra = ['--diagonal_noise', 0, '--fat_fraction', .5]
            result = self.generate(dist, first, *extra)
            self.generate(dist, second, *extra)
            self.assertEqual(first.read_bytes(), second.read_bytes())
            boxes = self.rectangles(first)
            if dist == 'diagonal':
                for x0, y0, x1, y1 in boxes:
                    self.assertAlmostEqual(((x0 + x1) / 2 + 180) / 360,
                                           ((y0 + y1) / 2 + 90) / 180, delta=1e-5)
            if dist == 'mixed_fat':
                self.assertTrue(any(x1 - x0 > 1 for x0, _, x1, _ in boxes))
                self.assertTrue(any(x1 - x0 < .01 for x0, _, x1, _ in boxes))
                self.assertTrue(0 < json.loads(result.stdout)['fat_count'] < 64)
            if BENCH:
                query = self.root / 'queries.csv'
                query.write_text('query_id,xmin,ymin,xmax,ymax\n0,-180,-90,180,90\n')
                run = subprocess.run([BENCH, '--data_file', str(first), '--query_file', str(query),
                    '--output_prefix', str(self.root / dist), '--initial_count', '32',
                    '--insert_fraction', '.25', '--delete_fraction', '.25'],
                    text=True, capture_output=True)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                self.assertIn('checked_queries=3/3 missing_ids=0 extra_ids=0', run.stdout)

    def test_generator_rejects_invalid_parameters_without_replacing_output(self):
        output = self.root / 'objects.wkt'
        self.generate('uniform', output)
        before = output.read_bytes()
        self.generate('uniform', output, ok=False)
        for args in (['--num', 0], ['--num', -1], ['--xmin', 'nan'],
                     ['--max_width', 1000], ['--fat_fraction', 2],
                     ['--min_width', 1e-30, '--max_width', 1e-30],
                     ['--diagonal_noise', -1]):
            self.generate('mixed_fat', output, '--overwrite', *args, ok=False)
            self.assertEqual(output.read_bytes(), before)

    def test_characterize_hand_computed_intervals_and_degenerate_domain(self):
        if not CHARACTERIZE:
            self.skipTest('requires C++ characterization executable')
        data, output = self.root / 'known.wkt', self.root / 'stats.csv'
        # Morton keys: (0,0)=0, (1,0)=1, (1,1)=3, (2,0)=4.
        data.write_text('POINT (0 0)\nLINESTRING (0 0, 1 0)\n'
                        'POLYGON ((0 0, 1 0, 1 1, 0 1, 0 0))\nPOINT (2 0)\n')
        command = [CHARACTERIZE, '--data_file', str(data), '--output_csv', str(output),
                   '--cell_xmin', '0', '--cell_ymin', '0', '--cell_size', '1']
        result = subprocess.run(command, text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        with output.open() as stream:
            metrics = {r['metric']: r['value'] for r in csv.DictReader(stream)}
        expected = {'object_count': 4, 'geometry_type.Point': 2, 'geometry_type.LineString': 1,
                    'geometry_type.Polygon': 1, 'coordinate_count': 9, 'mean_vertices': 2.25,
                    'mean_mbr_area': .25, 'mean_sfc_span': 1, 'overlap_pairs': 3,
                    'mean_interval_overlaps': 1.5, 'p95_interval_overlaps': 2,
                    'pair_overlap_fraction': .5, 'mean_normalized_mbr_area': .125,
                    'mean_normalized_sfc_span': .25}
        for key, value in expected.items():
            self.assertAlmostEqual(float(metrics[key]), value, msg=key)
        data.write_text('POINT (0 0)\n')
        result = subprocess.run(command, text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        with output.open() as stream:
            metrics = {r['metric']: r['value'] for r in csv.DictReader(stream)}
        self.assertEqual(metrics['mean_normalized_mbr_area'], '')
        self.assertEqual(metrics['mean_normalized_sfc_span'], '')
        self.assertEqual(float(metrics['pair_overlap_fraction']), 0)
        before = data.read_bytes()
        bad = [CHARACTERIZE, '--data_file', str(data), '--output_csv', str(data)]
        self.assertNotEqual(subprocess.run(bad, capture_output=True).returncode, 0)
        self.assertEqual(data.read_bytes(), before)

    def test_public_java_calibration_pipeline(self):
        if not JAVA:
            self.skipTest('requires optional Java/JTS pipeline')
        objects = self.root / 'objects.wkt'
        self.run_cli('generate_synthetic.py', '--dist', 'mixed_fat', '--num', 1000,
                     '--seed', 42, '--output_file', objects)
        classes = self.root / 'classes'
        classes.mkdir()
        source = PACKAGE / 'java/jts-query-generator/src/main/java/org/glin/repro/JtsKnnQueryGenerator.java'
        compile_result = subprocess.run([JAVAC, '--release', '11', '-cp', JTS,
            '-d', str(classes), str(source)], capture_output=True, text=True)
        self.assertEqual(compile_result.returncode, 0, compile_result.stderr)
        for name, seed, count in [('eval', 42, 8), ('candidates', 2026, 64)]:
            result = subprocess.run([JAVA, '-cp', str(classes) + os.pathsep + JTS,
                'org.glin.repro.JtsKnnQueryGenerator', '--data_file', str(objects),
                '--limit', '1000', '--query_count', str(count), '--selectivities', '1%',
                '--seed', str(seed), '--output_prefix', str(self.root / name)],
                capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        evaluation, candidates = self.root / 'eval_1pct.csv', self.root / 'candidates_1pct.csv'
        training = self.root / 'training.csv'
        self.run_cli('prepare_query_pool.py', 'select', '--candidates', candidates,
            '--evaluation', evaluation, '--output', training, '--count', 8,
            '--evaluation-count', 8, '--object-count', 1000, '--selectivity', '1%')
        self.run_cli('prepare_query_pool.py', 'check', '--training', training,
            '--evaluation', evaluation, '--training-count', 8, '--evaluation-count', 8,
            '--object-count', 1000, '--selectivity', '1%')
        run = subprocess.run([BENCH, '--data_file', str(objects), '--query_file', str(evaluation),
            '--partition_training_query_file', str(training), '--initial_count', '500',
            '--insert_fraction', '.25', '--delete_fraction', '.25', '--block_size', '64',
            '--cost_partition_min_block_size', '32', '--cost_partition_max_block_size', '128',
            '--cost_partition_step', '32', '--output_prefix', str(self.root / 'result')],
            capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn('checked_queries=24/24 missing_ids=0 extra_ids=0', run.stdout)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--bench')
    parser.add_argument('--characterize')
    parser.add_argument('--java')
    parser.add_argument('--javac')
    parser.add_argument('--jts')
    args, remaining = parser.parse_known_args()
    BENCH, CHARACTERIZE = args.bench, args.characterize
    JAVA, JAVAC, JTS = args.java, args.javac, args.jts
    unittest.main(argv=[sys.argv[0]] + remaining)
