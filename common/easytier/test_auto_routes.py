"""Direct/relay recovery with real EasyTier nodes, loopback only, without TUN.

Uses the official 2.6.4 runtime (connector RPC) and Beam's test_id_toml tool.
A disposable TCP gate simulates the availability of a direct internet path.
Automatic hole punching is disabled ONLY in this fixture to make that path
controllable; production profile flags are checked before the override.
No public nodes, STUN traffic, routes, firewall, elevation or installed Beam.
"""
import argparse
import json
from pathlib import Path
import select
import socket
import subprocess
import threading
import time
import tomllib

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--easytier', type=Path, required=True)
parser.add_argument('--tool', type=Path, required=True)
parser.add_argument('--work', type=Path, required=True)
args = parser.parse_args()
run = args.work.resolve()
assert run.is_relative_to(Path('C:/Temp')) and not run.exists(), 'Use a fresh disposable folder'
run.mkdir()
core, cli = args.easytier / 'easytier-core.exe', args.easytier / 'easytier-cli.exe'
processes, gates, results = [], [], []
service = None
stopping = threading.Event()


def port():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


def query(rpc, *command):
    result = subprocess.run([str(cli), '--rpc-portal', f'127.0.0.1:{rpc}', '--instance-name', 'Beam',
                             '--output', 'json', *command], capture_output=True, text=True, timeout=6)
    if result.returncode: return None
    try: return json.loads(result.stdout)
    except ValueError: return result.stdout


def start(name, config):
    directory = run / name
    directory.mkdir()
    (directory / 'core.toml').write_text(config, encoding='utf-8')
    rpc = port()
    with (directory / 'core.log').open('wb') as log:
        processes.append(subprocess.Popen([str(core), '--disable-env-parsing', '--config-file',
            str(directory / 'core.toml'), '--rpc-portal', f'127.0.0.1:{rpc}', '--stun-servers', '--stun-servers-v6'],
            stdout=log, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW))
    return rpc


def wait(predicate, name, seconds=35):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        if predicate():
            results.append(name)
            print('PASS:', name, flush=True)
            return
        time.sleep(.3)
    raise AssertionError(name)


class Gate:
    def __init__(self, listen, destination):
        self.closed = threading.Event()
        self.connections = []
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(('127.0.0.1', listen))
        self.listener.listen()
        self.listener.settimeout(.2)
        self.destination = destination
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while not self.closed.is_set():
            try: incoming, _ = self.listener.accept()
            except OSError: continue
            try: outgoing = socket.create_connection(('127.0.0.1', self.destination), timeout=2)
            except OSError:
                incoming.close()
                continue
            self.connections.extend([incoming, outgoing])
            threading.Thread(target=self.copy, args=(incoming, outgoing), daemon=True).start()

    def copy(self, incoming, outgoing):
        try:
            while not self.closed.is_set():
                for source in select.select([incoming, outgoing], [], [], .2)[0]:
                    data = source.recv(65536)
                    if not data: return
                    (outgoing if source is incoming else incoming).sendall(data)
        except (OSError, ValueError): pass
        finally:
            incoming.close()
            outgoing.close()

    def close(self):
        self.closed.set()
        self.listener.close()
        for connection in list(self.connections):
            try: connection.shutdown(socket.SHUT_RDWR)
            except OSError: pass
            connection.close()


try:
    common_port, host_port, gate_port = port(), port(), port()
    start('common', f'instance_name = "Beam"\nlisteners = ["tcp://127.0.0.1:{common_port}"]\n'
          '[network_identity]\nnetwork_name = "route-fixture"\nnetwork_secret = "fixture"\n'
          '[flags]\nno_tun = true\nbind_device = false\ndisable_upnp = true\n')

    def profile(role, listen):
        text = subprocess.run([str(args.tool), '482913557', role, f'tcp://127.0.0.1:{common_port}',
                               '47000', '0'], check=True, capture_output=True, text=True).stdout
        flags = tomllib.loads(text)['flags']
        assert flags['need_p2p'] and not flags['disable_p2p'] and not flags['lazy_p2p']
        assert not flags['latency_first'] and not flags['p2p_only']
        # Deterministic gate: automatic endpoint discovery must not bypass it.
        return text.replace('udp://0.0.0.0:0', f'tcp://127.0.0.1:{listen}').replace(
            'disable_p2p = false', 'disable_p2p = true').replace('need_p2p = true', 'need_p2p = false').replace(
            '[flags]\n', '[flags]\nno_tun = true\nbind_device = false\n')

    start('host', profile('host', host_port))
    client = start('client', profile('client', port()))

    service = socket.socket()
    service.bind(('127.0.0.1', 46995))
    service.listen()
    service.settimeout(.2)
    def serve():
        while not stopping.is_set():
            try: connection, _ = service.accept()
            except OSError: continue
            with connection:
                try: connection.sendall(b'BEAM-ROUTE-PROBE')
                except OSError: pass
    threading.Thread(target=serve, daemon=True).start()

    forward = port()
    def payload():
        try:
            with socket.create_connection(('127.0.0.1', forward), timeout=2) as connection:
                connection.settimeout(2)
                return connection.recv(64) == b'BEAM-ROUTE-PROBE'
        except OSError: return False

    def route():
        return next((row.get('cost') for row in query(client, 'peer') or []
                     if row.get('ipv4') == '10.200.122.1'), None)

    wait(lambda: route() not in (None, 'Local', 'p2p'), 'Relay is available when direct path is absent')
    assert query(client, 'port-forward', 'add', 'tcp', f'127.0.0.1:{forward}', '10.200.122.1:46995') is not None
    wait(payload, 'Beam stream port carries traffic over the initial relay')
    gate = Gate(gate_port, host_port)
    gates.append(gate)
    assert query(client, 'connector', 'add', f'tcp://127.0.0.1:{gate_port}') is not None
    wait(lambda: route() == 'p2p', 'An available direct path replaces relay without restarting the network')
    wait(payload, 'Beam stream port carries traffic over the direct path')
    gate.close()
    wait(lambda: route() not in (None, 'Local', 'p2p'), 'Loss of direct path restores relay without restarting the network', 50)
    wait(payload, 'Beam stream port remains reachable over fallback relay')
    gate = Gate(gate_port, host_port)
    gates.append(gate)
    wait(lambda: route() == 'p2p', 'Direct path is selected again after recovery', 50)
    wait(payload, 'Beam stream port remains reachable after direct recovery')
    assert all(process.poll() is None for process in processes)
finally:
    stopping.set()
    if service: service.close()
    for gate in gates: gate.close()
    for process in processes:
        if process.poll() is None: process.terminate()
    for process in processes:
        try: process.wait(6)
        except subprocess.TimeoutExpired: process.kill(); process.wait(6)
    (run / 'results.json').write_text(json.dumps({'passed': results, 'adapter_created': False}, indent=2) + '\n', encoding='utf-8')
