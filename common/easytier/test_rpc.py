"""Check the compiled Beam runtime's loopback RPC without creating an adapter.

Usage: python test_rpc.py path/to/runtime [--results result.json]
Only a fresh disposable profile and processes created by this test are used.
"""
import argparse
import json
from pathlib import Path
import socket
import subprocess
import tempfile
import time
import uuid

parser = argparse.ArgumentParser()
parser.add_argument('runtime', type=Path)
parser.add_argument('--results', type=Path)
args = parser.parse_args()
runtime = args.runtime.resolve()
with socket.socket() as reservation:
    reservation.bind(('127.0.0.1', 0))
    port = reservation.getsockname()[1]
checks = []

def check(value, message):
    if not value:
        raise AssertionError(message)
    checks.append(message)
    print('PASS:', message, flush=True)

with tempfile.TemporaryDirectory(prefix='beam-easytier-rpc-') as temporary:
    root = Path(temporary)
    assert root.parent.samefile(Path(tempfile.gettempdir()))
    secret = uuid.uuid4().hex + uuid.uuid4().hex
    config = root / 'profile.toml'
    config.write_text('instance_name = "Beam"\nipv4 = "10.223.199.1/24"\n'
                      'listeners = ["udp://127.0.0.1:0"]\n'
                      '[network_identity]\nnetwork_name = "beam-rpc-' + uuid.uuid4().hex +
                      '"\nnetwork_secret = "' + secret + '"\n'
                      '[flags]\nno_tun = true\nbind_device = false\ndisable_upnp = true\n'
                      'relay_network_whitelist = ""\n', encoding='utf-8')
    process = subprocess.Popen([str(runtime / 'easytier-core.exe'), '--disable-env-parsing',
                                '--config-file', str(config), '--rpc-portal', f'127.0.0.1:{port}'],
                               cwd=runtime, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                               creationflags=subprocess.CREATE_NO_WINDOW)
    try:
        def query(*command):
            return subprocess.run([str(runtime / 'easytier-cli.exe'), '--rpc-portal',
                                   f'127.0.0.1:{port}', '--instance-name', 'Beam',
                                   '--output', 'json', *command], cwd=runtime,
                                  capture_output=True, text=True, timeout=6,
                                  creationflags=subprocess.CREATE_NO_WINDOW)
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            result = query('peer')
            if result.returncode == 0:
                break
            assert process.poll() is None, 'Runtime did not start without Npcap'
            time.sleep(.1)
        check(result.returncode == 0 and isinstance(json.loads(result.stdout), list),
              'Peer table available on loopback RPC')
        result = query('node', 'info')
        check(result.returncode == 0 and json.loads(result.stdout).get('config') == '',
              'Node information excludes its private configuration')
        result = query('node', 'config')
        check(result.returncode == 0 and json.loads(result.stdout) == '' and secret not in result.stdout,
              'Network invitation key cannot be read through node config')
        for command in [('connector', 'add', 'udp://127.0.0.1:9'),
                        ('port-forward', 'add', 'tcp', '127.0.0.1:1', '127.0.0.1:9')]:
            result = query(*command)
            reason = result.stderr.lower()
            check(result.returncode != 0 and ('invalid service' in reason or 'invalidservicekey' in reason),
                  'Privileged RPC service rejected: ' + command[0])
    finally:
        process.terminate()
        process.wait(5)
if args.results:
    args.results.write_text(json.dumps({'passed': checks}, indent=2) + '\n', encoding='utf-8')
