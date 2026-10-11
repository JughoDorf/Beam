"""Opt-in, real EasyTier no-TUN probe against a verified disposable module.

Run with --module C:/Temp/beam-*/module. No installed Beam state, adapter,
listener, DHCP, routes, NAT punching or router configuration is used.
"""
import argparse
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--module', type=Path, required=True)
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
module = args.module.resolve()
assert module.is_relative_to(Path('C:/Temp')) and any(part.startswith('beam-') for part in module.parts)
helper = module / 'beam-easytier-host.exe'
defaults = re.findall(r'(?:tcp|udp)://[a-zA-Z0-9.-]+:11010', Path(__file__).with_name('nodes.h').read_text())
assert len(defaults) == 6
report = []
with tempfile.TemporaryDirectory(prefix='beam-node-tests-', dir='C:/Temp') as temporary:
    root = Path(temporary)
    closed = socket.socket(); closed.bind(('127.0.0.1', 0))
    closed_uri = 'tcp://127.0.0.1:' + str(closed.getsockname()[1])
    try:
        for name, request in [('mixed', closed_uri + '\n' + '\n'.join(defaults)), ('automatic', '')]:
            check = root / name; check.mkdir(); (check/'request.txt').write_text(request)
            process = subprocess.Popen([helper, '--check-nodes', check, str(os.getpid())], creationflags=subprocess.CREATE_NO_WINDOW)
            seen = []
            deadline = time.monotonic() + 50
            while process.poll() is None and time.monotonic() < deadline:
                try: seen.append(json.loads((check/'result.json').read_text()))
                except (FileNotFoundError, json.JSONDecodeError): pass
                time.sleep(.1)
            if process.poll() is None: process.kill(); process.wait(); raise AssertionError('Bounded node probe timed out')
            final = json.loads((check/'result.json').read_text())
            assert process.returncode == 0 and not final['checking'] and not final.get('error'), final
            assert any(row['reachable'] for row in final['nodes']), final
            assert all('secret' not in json.dumps(snapshot) and 'network' not in json.dumps(snapshot) for snapshot in seen)
            assert not list(check.rglob('*.toml')), 'Temporary random credentials must be removed'
            if name == 'mixed':
                assert final['nodes'][0]['uri'] == closed_uri and not final['nodes'][0]['reachable']
                assert closed_uri not in final['recommended'] and len(final['nodes']) == 7
                assert any(s['checking'] for s in seen), 'Async progress should be observable'
            else: assert final['source'] in ('catalog', 'fallback') and len(final['nodes']) <= 8
            report.append({'scenario': name, 'result': final})
        # Track parent lifetime: an unavailable node must not leave an orphan core.
        parent = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)'], creationflags=subprocess.CREATE_NO_WINDOW)
        check = root/'parent'; check.mkdir(); (check/'request.txt').write_text(closed_uri)
        child = subprocess.Popen([helper, '--check-nodes', check, str(parent.pid)], creationflags=subprocess.CREATE_NO_WINDOW)
        time.sleep(.8); parent.kill(); parent.wait(); child.wait(timeout=5)
        assert not list(check.rglob('*.toml'))
        report.append({'scenario': 'parent_exit', 'passed': True})
    finally: closed.close()
args.output.write_text(json.dumps(report, indent=2), encoding='utf-8')
print('PASS: actual EasyTier protocol, unreachable node exclusion, fallback catalog, bounded progress, private-key cleanup and parent lifetime')
