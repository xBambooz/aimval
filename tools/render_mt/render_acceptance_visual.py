#!/usr/bin/env python3
"""Compare decoded RGB8 captures and write an RGB PPM difference heatmap."""
import argparse
import json
from pathlib import Path
from render_acceptance import visual


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('baseline', type=Path)
    p.add_argument('candidate', type=Path)
    p.add_argument('--heatmap', type=Path, required=True)
    p.add_argument('--tolerance', type=int, default=0)
    p.add_argument('--justification')
    args = p.parse_args()
    try:
        if args.tolerance and not (args.justification or '').strip():
            raise ValueError('nonzero tolerance requires a justification')
        if args.heatmap.resolve() in (args.baseline.resolve(), args.candidate.resolve()):
            raise ValueError('heatmap must not overwrite inputs')
        a, b = [json.loads(f.read_text()) for f in (args.baseline, args.candidate)]
        required = ('scene', 'camera_replay_sha256', 'resolution', 'fov', 'animation_seed', 'animation_time', 'asset_sha256', 'settings_sha256')
        if any(a.get('metadata', {}).get(k) is None or b.get('metadata', {}).get(k) is None for k in required):
            raise ValueError('missing capture metadata')
        if any(a['metadata'][k] != b['metadata'][k] for k in required):
            raise ValueError('mismatched capture metadata')
        if a['metadata']['resolution'] != [a['width'], a['height']] or b['metadata']['resolution'] != [b['width'], b['height']]:
            raise ValueError('resolution does not match pixels')
        result, heat = visual(a, b, args.tolerance)
        args.heatmap.write_bytes(heat)
        result['justification'] = args.justification
        if result['status'] == 'PASS' and result['review_required']:
            result['status'] = 'BLOCKED'
    except (OSError, ValueError, TypeError, KeyError, AttributeError) as e:
        result = dict(status='BLOCKED', error=str(e))
    result['native_acceptance'] = 'BLOCKED'
    print(json.dumps(result, indent=2))
    return {'PASS': 0, 'FAIL': 1, 'BLOCKED': 2}[result['status']]


if __name__ == '__main__':
    raise SystemExit(main())
