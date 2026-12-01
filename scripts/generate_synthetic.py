#!/usr/bin/env python3
"""Generate seeded uniform, diagonal, or mixed-size rectangle WKT data."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import random

from _data_common import output_file


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--dist', choices=('uniform', 'diagonal', 'mixed_fat'), default='uniform')
    parser.add_argument('--num', type=int, default=10000)
    parser.add_argument('--seed', type=int, default=42)
    parser.add_argument('--output_file', type=Path, required=True)
    parser.add_argument('--overwrite', action='store_true')
    defaults = dict(xmin=-180., xmax=180., ymin=-90., ymax=90.,
                    min_width=.0001, max_width=.001, min_height=.0001, max_height=.001,
                    fat_fraction=.01, fat_min_width=30., fat_max_width=120.,
                    fat_min_height=15., fat_max_height=60., diagonal_noise=.01)
    for key, value in defaults.items():
        parser.add_argument('--' + key, type=float, default=value)
    args = parser.parse_args()
    try:
        if args.num <= 0 or args.seed < 0:
            raise ValueError('--num must be positive and --seed nonnegative')
        if not all(math.isfinite(getattr(args, key)) for key in defaults):
            raise ValueError('All numeric parameters must be finite')
        dx, dy = args.xmax - args.xmin, args.ymax - args.ymin
        if not (math.isfinite(dx) and math.isfinite(dy) and dx > 0 and dy > 0):
            raise ValueError('Invalid coordinate domain')
        if not 0 <= args.fat_fraction <= 1 or args.diagonal_noise < 0:
            raise ValueError('Invalid fat_fraction or diagonal_noise')
        # Check active populations only; rectangles are never clipped to the boundary.
        prefixes = [''] + (['fat_'] if args.dist == 'mixed_fat' else [])
        for prefix in prefixes:
            for dimension, extent, lo, hi in (('width', dx, args.xmin, args.xmax),
                                               ('height', dy, args.ymin, args.ymax)):
                minimum = getattr(args, prefix + 'min_' + dimension)
                maximum = getattr(args, prefix + 'max_' + dimension)
                if not 0 < minimum <= maximum < extent:
                    raise ValueError('Sizes must be positive, ordered and smaller than domain')
                # Reject sub-ULP sizes that can collapse at the domain endpoints.
                if lo + minimum == lo or hi - minimum == hi:
                    raise ValueError('Size too small for coordinate precision')
        rng, digest = random.Random(args.seed), hashlib.sha256()
        fat_count = 0
        with output_file(args.output_file, args.overwrite) as stream:
            for _ in range(args.num):
                fat = args.dist == 'mixed_fat' and rng.random() < args.fat_fraction
                fat_count += int(fat)
                prefix = 'fat_' if fat else ''
                width = rng.uniform(getattr(args, prefix + 'min_width'), getattr(args, prefix + 'max_width'))
                height = rng.uniform(getattr(args, prefix + 'min_height'), getattr(args, prefix + 'max_height'))
                tx = rng.random()
                ty = min(1., max(0., tx + rng.gauss(0., args.diagonal_noise))) if args.dist == 'diagonal' else rng.random()
                x0, y0 = args.xmin + tx * (dx - width), args.ymin + ty * (dy - height)
                x1, y1 = min(args.xmax, x0 + width), min(args.ymax, y0 + height)
                if not x0 < x1 or not y0 < y1:
                    raise ValueError('Rectangle collapsed at coordinate precision')
                coords = ((x0, y0), (x1, y0), (x1, y1), (x0, y1), (x0, y0))
                line = 'POLYGON ((' + ', '.join('{:.17g} {:.17g}'.format(x, y) for x, y in coords) + '))\n'
                stream.write(line)
                digest.update(line.encode('utf-8'))
        report = vars(args).copy()
        report.update(output_file=str(args.output_file), fat_count=fat_count, sha256=digest.hexdigest())
        print(json.dumps(report, sort_keys=True))
    except (OSError, ValueError, OverflowError) as error:
        parser.exit(1, 'generate_synthetic: {}\n'.format(error))


if __name__ == '__main__':
    main()
