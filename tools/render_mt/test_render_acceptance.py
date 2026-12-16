import copy
import unittest
from render_acceptance import audit, paired, visual, trace_ok, schedule_ok, MATCH, METRICS, CHECKS, STEPS


def fixture():
    manifest = dict.fromkeys(MATCH, 'fixture')
    manifest['runs'] = 3
    result = dict(schema_version=1, kind='synthetic', cpu_backlog_bound=2, checks=dict.fromkeys(CHECKS, True))
    for side, mode in [('baseline', 'legacy_threaded'), ('candidate', 'parallel_cpu')]:
        runs = []
        for i in range(1, 4):
            frames = [dict(frame_id=j, frame_time_ms=10, invalid_reason=None, cpu_backlog=1, steps=[[s, 1 if k < 10 else 2, k] for k,s in enumerate(STEPS)]) for j in (1,2,3)]
            if side == 'candidate':
                for f in frames:
                    f['schedule'] = dict(status='submitted', serial_nodes=0, dispatched_nodes=31, completed_nodes=31)
            metrics = dict.fromkeys(METRICS, 10)
            if side == 'candidate':
                metrics['mean_fps'] = 11
            runs.append(dict(pair_id=i, schema_version=1, kind='synthetic', complete=True, invalid_reasons={}, valid_frames=3, frames=frames, metrics=metrics, fallback=False, effective=dict(pipeline='fixture', lag=1, present={}, reflex={})))
        result[side] = dict(mode=mode, manifest=copy.deepcopy(manifest), runs=runs)
    return result


class AcceptanceTests(unittest.TestCase):
    def test_pass_synthetic_never_activates(self):
        r = audit(fixture())
        self.assertEqual(r['evidence_status'], 'PASS')
        self.assertEqual(r['native_acceptance'], 'BLOCKED')
        self.assertEqual(r['activation'], 'BLOCKED')

    def test_regression(self):
        b = fixture()
        for r in b['candidate']['runs']:
            r['metrics']['p99_ms'] = 12
        self.assertEqual(audit(b)['gates']['p99_ms']['status'], 'FAIL')
        self.assertEqual(audit(b)['recommendation'], 'rollback candidate stage')

    def test_missing_gpu(self):
        b = fixture()
        b['candidate']['runs'][0]['metrics']['gpu_ms'] = None
        self.assertEqual(audit(b)['evidence_status'], 'BLOCKED')

    def test_mismatched_scene(self):
        b = fixture()
        b['candidate']['manifest']['scene'] = 'other'
        self.assertEqual(audit(b)['gates']['matching']['status'], 'FAIL')

    def test_frame_gap(self):
        b = fixture()
        b['baseline']['runs'][0]['frames'][1]['frame_id'] = 7
        self.assertEqual(audit(b)['gates']['baseline.1.frames']['status'], 'FAIL')

    def test_noise(self):
        self.assertEqual(paired([10]*3, [10,10.3,10.6], 'p99_ms')['status'], 'BLOCKED')
        self.assertEqual(paired([10]*3, [10.5]*3, 'latency_p95_ms')['status'], 'FAIL')

    def test_trace(self):
        steps = fixture()['baseline']['runs'][0]['frames'][0]['steps']
        self.assertTrue(trace_ok(steps, True))
        self.assertTrue(trace_ok([s for s in steps if s[0] != 'trigger_flash'], True))
        self.assertFalse(trace_ok(steps, False))
        steps[5][2] = 0
        self.assertFalse(trace_ok(steps, True))

    def test_schedule(self):
        self.assertTrue(schedule_ok(dict(status='submitted', serial_nodes=1, dispatched_nodes=30, completed_nodes=31)))
        self.assertFalse(schedule_ok(dict(status='submitted', serial_nodes=1, dispatched_nodes=31, completed_nodes=31)))
        self.assertFalse(schedule_ok(dict(status='cancelled', serial_nodes=1, dispatched_nodes=30, completed_nodes=31)))

    def test_backlog_and_fallback(self):
        b = fixture()
        b['candidate']['runs'][0]['frames'][0]['cpu_backlog'] = 3
        b['candidate']['runs'][1]['fallback'] = True
        r = audit(b)['gates']
        self.assertEqual(r['candidate.1.backlog']['status'], 'FAIL')
        self.assertEqual(r['candidate.2.fallback']['status'], 'FAIL')

    def test_visual(self):
        a = dict(width=1, height=1, rgb=[10,20,30])
        b = dict(width=1, height=1, rgb=[10,23,30])
        self.assertEqual(visual(a,a)[0]['status'], 'PASS')
        r, heat = visual(a,b)
        self.assertEqual(r['status'], 'FAIL')
        self.assertTrue(heat.endswith(bytes([3,0,0])))
        self.assertTrue(visual(a,b,3)[0]['review_required'])
        with self.assertRaises(ValueError):
            visual(a,dict(width=2,height=1,rgb=[0]*6))

    def test_missing_pair(self):
        b = fixture()
        b['candidate']['runs'].pop()
        self.assertEqual(audit(b)['gates']['pairing']['status'], 'BLOCKED')


if __name__ == '__main__':
    unittest.main()
