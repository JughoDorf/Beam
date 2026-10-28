"""Pure receipt/config checks; no Windows API, process or native fixture runs."""
import copy
import importlib.util
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest

spec = importlib.util.spec_from_file_location('cpu_abba', Path(__file__).with_name('cpu_abba.py'))
bench = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bench)


class CpuComparisonTests(unittest.TestCase):
    def test_settings_keep_identity_and_other_sections(self):
        original = b'\xef\xbb\xbf[General]\r\nbeamviewonly=false\r\ncertificate=@ByteArray(test)\r\n[other]\r\nbeamviewonly=keep\r\n'
        changed = bench.general_settings(original, {'beamviewonly': 'true', 'mdns': 'false'}).decode()
        self.assertIn('certificate=@ByteArray(test)', changed)
        self.assertIn('[General]\nbeamviewonly=true', changed.replace('certificate=@ByteArray(test)\n', ''))
        self.assertIn('[other]\nbeamviewonly=keep', changed)
        self.assertEqual(changed.count('mdns=false'), 1)

    def test_receipt_rejects_missing_source_stale_video_and_wrong_path(self):
        with tempfile.TemporaryDirectory(prefix='beam-cpu-receipt-') as temporary:
            root = Path(temporary)
            out, fixture = root / 'results', root / 'fixture'
            out.mkdir(); fixture.mkdir()
            args = SimpleNamespace(root=root, variant='fixture', seconds=80)
            run = dict(tag='sample-lan1g-0', alive=True, session_active_end=True, requested_duration_completed=True,
                       forwarder_health=dict(accounting_complete=True, io_error_free=True, ingress_fully_recognized=True),
                       relay_error_count=0, forwarder=dict(lost_in_bursts=0, dropped_queue=0),
                       report=dict(last_video_age_ms=100, fresh_video_windows=75),
                       source_status_parse_errors=0, source=dict(windows=75, hidden_windows=0, minimized_windows=0,
                       viewer_overlap_windows=0, min_paint_fps=160), resources_timeline='timeline.json',
                       client=dict(rendered_fps=120))
            (out / 'sample-thread-resources.json').write_text(json.dumps({'client': {'top_threads': [{'name': 'PacerRender', 'cpu_core_pct': 5}]}}))
            (out / 'timeline.json').write_text(json.dumps({'client': [dict(t=i, cpu_core_pct=12, mcycles_per_s=240,
                     owned_sdl_windows=[dict(width=960, height=540, dpi=144)]) for i in range(75)]}))
            log = 'Using separate device for decoding and rendering\nDecoder texture access: bind (fence: monitored)\nUsing D3D11VA accelerated renderer\nVideo stream is 1920x1080x120 (format 0x1)\n'
            (fixture / 'client-sample-lan1g-0.log').write_text(log)
            def evaluate(value, mode='A'):
                (out / 'sample-hard.jsonl').write_text(json.dumps(value) + '\n')
                return bench.result(args, 'sample', mode)
            good = evaluate(run)
            self.assertTrue(good['comparable'], good['checks'])
            self.assertEqual(good['cpu_ms_per_rendered_frame'], 1)
            self.assertEqual(good['million_cycles_per_rendered_frame'], 2)
            self.assertEqual(good['resources_summary']['client']['top_threads'][0]['name'], 'PacerRender')
            self.assertFalse(evaluate(run, 'B')['comparable'])
            for field, value in [('source', {}), ('report', {}), ('requested_duration_completed', False), ('alive', False)]:
                damaged = copy.deepcopy(run); damaged[field] = value
                self.assertFalse(evaluate(damaged)['comparable'], field)
            for field, value in [('last_video_age_ms', 6000), ('fresh_video_windows', 0)]:
                damaged = copy.deepcopy(run); damaged['report'][field] = value
                self.assertFalse(evaluate(damaged)['comparable'], field)
            for field, value in [('minimized_windows', 1), ('viewer_overlap_windows', 2), ('min_paint_fps', 20)]:
                damaged = copy.deepcopy(run); damaged['source'][field] = value
                self.assertFalse(evaluate(damaged)['comparable'], field)


if __name__ == '__main__':
    unittest.main()
