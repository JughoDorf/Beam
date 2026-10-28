"""Portable checks of the real receipt helpers without starting a Windows fixture."""
import ast
import json
from pathlib import Path
import statistics
import re
import tempfile
import unittest

# hard_bench is a command-line fixture with Windows-only imports and side effects.
# Compile only its actual pure helper definitions; do not reimplement their logic here.
source = Path(__file__).with_name('hard_bench.py')
names = {'global_stats', 'drift', 'report_summary', 'forwarder_health', 'source_summary'}
tree = ast.parse(source.read_text(encoding='utf-8'))
functions = [node for node in tree.body if isinstance(node, ast.FunctionDef) and node.name in names]
assert len(functions) == len(names)
namespace = {'json': json, 'statistics': statistics, 're': re}
exec(compile(ast.Module(body=functions, type_ignores=[]), str(source), 'exec'), namespace)


class Receipts(unittest.TestCase):
    def test_minimized_and_slow_source_is_not_reported_as_network_failure(self):
        rows = [dict(elapsed_ms=5000, paint_fps=120, requested_fps=120, qt_visible=True, qt_minimized=False,
                     native_visible=True, native_minimized=False, viewer_overlap_fraction=0),
                dict(elapsed_ms=10000, paint_fps=0, requested_fps=120, qt_visible=True, qt_minimized=True,
                     native_visible=True, native_minimized=True, viewer_overlap_fraction=.25)]
        result = namespace['source_summary'](rows)
        self.assertEqual(result['minimized_windows'], 1)
        self.assertEqual(result['slow_paint_windows'], 1)
        self.assertEqual(result['viewer_overlap_windows'], 1)
        self.assertEqual(result['max_viewer_overlap_fraction'], .25)
        self.assertIsNone(namespace['source_summary']([])['min_paint_fps'])

    def test_final_stats_not_an_earlier_session(self):
        text = 'Incoming frame rate from network: 120.0\nGlobal video stats\nIncoming frame rate from network: 60.5\n'
        result = namespace['global_stats'](text)
        self.assertEqual(result['received_fps'], 60.5)
        self.assertIsNone(result['rendered_fps'])

    def test_warmed_resource_trend_is_not_startup_delta(self):
        rows = [dict(t=float(i), private_mb=100 + .25 * i, handles=10 + i) for i in range(121)]
        result = namespace['drift'](rows, {'private_mb_delta': 30, 'threads_max': 8})
        self.assertAlmostEqual(result['private_mb_per_hour'], 900)
        self.assertEqual(result['handles_end'], 130)
        self.assertIsNone(namespace['drift'](rows[:40], {})['private_mb_per_hour'])

    def test_long_warmup_then_flat_is_not_a_leak(self):
        # Measured soak shape: 190 -> 240 MB over the first 150 s, then flat for ten minutes.
        rows = [dict(t=float(i), private_mb=190 + 50 * min(i, 150) / 150, handles=900) for i in range(600)]
        self.assertAlmostEqual(namespace['drift'](rows, {})['private_mb_per_hour'], 0, places=6)

    def test_recent_history_and_whole_session_are_identified(self):
        video = dict(rendered_fps=60, network_frame_drop_percent=0, rtt_ms=1)
        payload = dict(samples=[dict(video=video, video_age_ms=0), dict(video=video, video_age_ms=8000)],
                       client_version='2.3.4', network_feedback_revision=11, history_limit_ms=120000,
                       session_summary=dict(elapsed_ms=3600000, sample_count=3600))
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'report.json'
            path.write_text(json.dumps(payload), encoding='utf-8')
            result = namespace['report_summary'](path, 60)
        self.assertEqual(result['windows'], 2)
        self.assertEqual(result['fresh_video_windows'], 1)
        self.assertEqual(result['last_video_age_ms'], 8000)
        self.assertEqual(result['session_summary']['sample_count'], 3600)
        self.assertEqual(result['history_limit_ms'], 120000)

    def test_intentional_loss_is_distinct_from_broken_accounting(self):
        stats = dict(stats_version=2, forwarded=3, lost_in_bursts=1, dropped_queue=1,
                     server_send_drops=0, no_client_drops=0, queued_packets=1, server_packets=6,
                     client_forwarded=2, client_send_drops=0, client_packets=2, send_errors=0,
                     receive_errors=0, poll_errors=0, buffer_query_errors=0,
                     rtp_ingress_packets=6, unrecognized_ingress_packets=0)
        healthy = namespace['forwarder_health'](stats)
        self.assertTrue(healthy['accounting_complete'])
        self.assertTrue(healthy['io_error_free'])
        stats['forwarded'] = 4
        self.assertFalse(namespace['forwarder_health'](stats)['accounting_complete'])
        stats['send_errors'] = 1
        self.assertFalse(namespace['forwarder_health'](stats)['io_error_free'])
        stats['unrecognized_ingress_packets'] = 1
        self.assertFalse(namespace['forwarder_health'](stats)['ingress_fully_recognized'])
        unknown = namespace['forwarder_health']({'forwarded': 10})
        self.assertFalse(unknown['accounting_complete'])
        self.assertIsNone(unknown['io_error_free'])


if __name__ == '__main__':
    unittest.main()
