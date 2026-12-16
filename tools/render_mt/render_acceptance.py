#!/usr/bin/env python3
"""Phase 10 portable acceptance audit; never authorizes native activation."""
import argparse
import json
import math
import statistics
from pathlib import Path

STEPS = 'sleep simulation_start pump_messages input_sample drain apply_look advance fire trigger_flash simulation_end render_submit_start render render_submit_end present_start present present_end'.split()
METRICS = {'mean_fps': (-1, 3), 'one_percent_low_fps': (-1, 3), 'p95_ms': (1, 3), 'p99_ms': (1, 3), 'p99_9_ms': (1, 3), 'critical_path_ms': (1, 3), 'gpu_ms': (1, 3), 'latency_median_ms': (1, .25), 'latency_p95_ms': (1, .25)}
MATCH = ('scene', 'settings_sha256', 'hardware', 'driver', 'common_args', 'warmup_s', 'duration_s', 'frame_budget', 'runs', 'resolution', 'fov', 'camera_replay_sha256', 'animation_seed', 'animation_time', 'asset_sha256', 'latency_method')
CHECKS = ('debug_layer_clean', 'race_free', 'no_hangs', 'visual_review', 'lifecycle', 'input_parity', 'queue_bound_unchanged')
MODES = ('legacy_threaded', 'legacy_single', 'parallel_cpu', 'parallel_deferred')


def number(x):
    return type(x) in (int, float) and math.isfinite(x) and x >= 0


def trace_ok(steps, threaded):
    if not isinstance(steps, list) or any(not isinstance(s, list) or len(s) != 3 for s in steps):
        return False
    names = [s[0] for s in steps]
    if names not in (STEPS, [s for s in STEPS if s != 'trigger_flash']):
        return False
    if any(type(s[1]) != int or s[1] <= 0 or type(s[2]) != int or s[2] < 0 for s in steps):
        return False
    owner = steps[0][1]
    render = steps[names.index('render_submit_start')][1]
    return ((owner != render) == threaded and all(s[1] == (owner if i < names.index('render_submit_start') else render) for i, s in enumerate(steps)) and all(a[2] <= b[2] for a, b in zip(steps, steps[1:])))


def schedule_ok(s):
    # Phase 08 ScheduleResult: CPU nodes, not stage availability or GPU queue depth.
    if not isinstance(s, dict):
        return False
    a, b, c = (s.get(k) for k in ('serial_nodes', 'dispatched_nodes', 'completed_nodes'))
    return (all(type(x) == int and 0 <= x <= 31 for x in (a, b, c)) and not a & b and not c & ~(a | b) and s.get('status') == 'submitted' and c == 31 and (a | b) == 31)


def paired(a, b, key):
    direction, limit = METRICS[key]
    absolute = key.startswith('latency_')
    deltas = [direction * (y - x) * (1 if absolute else 100 / x) for x, y in zip(a, b)]
    center = statistics.median(deltas)
    # Conservative observed paired spread, not a confidence interval.
    noise = max(abs(x - center) for x in deltas)
    status = 'FAIL' if center - noise > limit else 'PASS' if center + noise <= limit else 'BLOCKED'
    return dict(status=status, degradation=center, noise=noise, limit=limit, units='ms' if absolute else 'percent')


def audit(bundle):
    gates = {}
    def gate(name, status, detail):
        gates[name] = dict(status=status, detail=detail)
    kind = bundle.get('kind')
    if bundle.get('schema_version') != 1 or kind not in ('synthetic', 'warp', 'native_hardware', 'physical_latency'):
        gate('schema', 'BLOCKED', 'unknown evidence schema or kind')
    a, b = bundle.get('baseline', {}), bundle.get('candidate', {})
    am, bm = a.get('manifest', {}), b.get('manifest', {})
    missing = [k for k in MATCH if am.get(k) is None or bm.get(k) is None or am.get(k) == '' or bm.get(k) == '']
    mismatch = [k for k in MATCH if k not in missing and am[k] != bm[k]]
    gate('matching', 'FAIL' if mismatch else 'BLOCKED' if missing else 'PASS', dict(missing=missing, mismatch=mismatch))
    mode = b.get('mode')
    mode_ok = a.get('mode') in MODES[:2] and mode in MODES[2:]
    gate('mode', 'PASS' if mode_ok else 'BLOCKED', 'explicit mode; no automatic activation')
    for k in CHECKS:
        v = bundle.get('checks', {}).get(k)
        gate(k, 'PASS' if v is True else 'FAIL' if v is False else 'BLOCKED', 'declared evidence; Phase 11 review required')
    ar, br = a.get('runs', []), b.get('runs', [])
    n = am.get('runs')
    pairs_ok = type(n) == int and n >= 3 and len(ar) == len(br) == n and [r.get('pair_id') for r in ar] == [r.get('pair_id') for r in br] == list(range(1, n + 1))
    gate('pairing', 'PASS' if pairs_ok else 'BLOCKED', 'all declared runs, >=3, same ordered pair IDs')
    for side, runs, entry in (('baseline', ar, a), ('candidate', br, b)):
        for i, r in enumerate(runs):
            tag = f'{side}.{i+1}'
            frames = r.get('frames', [])
            ids = [f.get('frame_id') for f in frames]
            complete = (r.get('schema_version') == 1 and r.get('complete') is True and r.get('kind') == ('synthetic' if kind == 'synthetic' else 'native_capture_unverified') and r.get('invalid_reasons') == {} and type(r.get('valid_frames')) == int and r['valid_frames'] == len(frames) and bool(frames))
            valid = complete and all(type(x) == int and x > 0 for x in ids) and all(y == x+1 for x, y in zip(ids, ids[1:])) and all(f.get('invalid_reason') is None and number(f.get('frame_time_ms')) and f['frame_time_ms'] > 0 for f in frames)
            gate(tag+'.frames', 'PASS' if valid else 'FAIL' if complete else 'BLOCKED', 'Phase 01 analyzed window; no dropped or invalid rows')
            threaded = entry.get('mode') != 'legacy_single'
            traces = valid and all(trace_ok(f.get('steps'), threaded) for f in frames)
            gate(tag+'.markers', 'PASS' if traces else 'FAIL' if valid and all(f.get('steps') is not None for f in frames) else 'BLOCKED', 'Phase 09 marker order and owners')
            if side == 'candidate':
                schedules = [f.get('schedule') for f in frames]
                gate(tag+'.schedule', 'BLOCKED' if not schedules or any(s is None for s in schedules) else 'PASS' if all(map(schedule_ok, schedules)) else 'FAIL', 'Phase 08 result; adapter not installed')
            backlog = [f.get('cpu_backlog') for f in frames]
            bound = bundle.get('cpu_backlog_bound')
            known = type(bound) == int and bound >= 0 and bool(backlog) and all(type(x) == int and x >= 0 for x in backlog)
            gate(tag+'.backlog', 'PASS' if known and max(backlog) <= bound else 'FAIL' if known else 'BLOCKED', 'CPU admitted frames, not GPU depth')
            gate(tag+'.fallback', 'PASS' if r.get('fallback') is False else 'FAIL' if r.get('fallback') is True else 'BLOCKED', 'fallback cannot prove candidate gain')
    effective = [r.get('effective') for r in ar + br]
    # Compare effective presentation, lag and Reflex fields; pipeline alias can differ.
    valid_effective = bool(effective) and all(isinstance(x, dict) and all(x.get(k) is not None for k in ('pipeline', 'lag', 'present', 'reflex')) for x in effective)
    comparable = valid_effective and all({k:v for k,v in x.items() if k != 'pipeline'} == {k:v for k,v in effective[0].items() if k != 'pipeline'} for x in effective)
    gate('effective', 'PASS' if comparable else 'FAIL' if valid_effective else 'BLOCKED', 'effective runtime settings')
    for key in METRICS:
        av, bv = ([r.get('metrics', {}).get(key) for r in rs] for rs in (ar, br))
        if pairs_ok and all(number(x) and x > 0 for x in av+bv):
            gates[key] = paired(av, bv, key)
        else:
            gate(key, 'BLOCKED', 'missing, invalid or unsupported measurement')
    gains = [gates[k] for k in ('mean_fps', 'p99_ms')]
    enough = any(g.get('degradation', 0) + g.get('noise', 0) <= -5 for g in gains)
    gate('cpu_gain', 'PASS' if enough else 'BLOCKED', '>=5% gain outside observed noise; CPU-bound qualification required')
    results = [g['status'] for g in gates.values()]
    status = 'FAIL' if 'FAIL' in results else 'BLOCKED' if 'BLOCKED' in results else 'PASS'
    return dict(schema_version=1, kind=kind, synthetic_policy_status=status if kind == 'synthetic' else None, evidence_status=status, native_acceptance='BLOCKED', activation='BLOCKED', recommendation='rollback candidate stage' if status == 'FAIL' else 'retain legacy defaults; await Phase 11', gates=gates)


def visual(a, b, tolerance=0):
    # Explicit decoded RGB8 pixels; exact by default. PPM heatmap output is portable.
    if type(tolerance) != int or not 0 <= tolerance <= 255:
        raise ValueError('invalid tolerance')
    w, h = a['width'], a['height']
    if type(w) != int or type(h) != int or w <= 0 or h <= 0 or (w,h) != (b['width'],b['height']):
        raise ValueError('image dimensions differ or invalid')
    x, y = a['rgb'], b['rgb']
    if len(x) != len(y) or len(x) != w*h*3 or any(type(v) != int or not 0 <= v <= 255 for v in x+y):
        raise ValueError('invalid RGB8 data')
    diff = [max(abs(x[i+j]-y[i+j]) for j in range(3)) for i in range(0,len(x),3)]
    ppm = f'P6\n{w} {h}\n255\n'.encode() + bytes(v for d in diff for v in (d,0,0))
    return dict(status='PASS' if max(diff) <= tolerance else 'FAIL', max_channel_delta=max(diff), changed_pixels=sum(d>0 for d in diff), tolerance=tolerance, review_required=any(diff)), ppm


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('bundle', type=Path)
    args = p.parse_args()
    try:
        result = audit(json.loads(args.bundle.read_text()))
    except (ValueError, TypeError, KeyError, AttributeError, OSError, OverflowError) as e:
        result = dict(schema_version=1, evidence_status='BLOCKED', native_acceptance='BLOCKED', activation='BLOCKED', error=str(e))
    print(json.dumps(result, indent=2, allow_nan=False))
    return 1 if result['evidence_status'] == 'FAIL' else 2 if result['evidence_status'] == 'BLOCKED' else 0


if __name__ == '__main__':
    raise SystemExit(main())
