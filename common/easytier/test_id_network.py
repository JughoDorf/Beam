"""Beam ID rendezvous and ACL check with real EasyTier 2.6.4 nodes, loopback only.

No virtual adapter (no_tun), no public nodes or STUN servers, no administrator rights.
A local "common node" stands in for a public EasyTier node. Host and client configurations
come from Beam's own code: test_id_toml.exe (profile.h + runtime_windows.h).

The official EasyTier 2.6.4 release is needed for its full local RPC (ACL statistics and
port forwards); Beam's module keeps that RPC read-only.

  cl /utf-8 /std:c++17 /EHsc common/easytier/test_id_toml.cpp /link bcrypt.lib advapi32.lib shell32.lib iphlpapi.lib
  python -I common/easytier/test_id_network.py --easytier <unpacked easytier-windows-x86_64> --tool test_id_toml.exe --work C:/Temp/beam2-id-run
"""
import argparse, json, socket, subprocess, sys, tempfile, threading, time, tomllib
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--easytier', type=Path, required=True)
parser.add_argument('--tool', type=Path, required=True)
parser.add_argument('--work', type=Path, required=True)
parser.add_argument('--base', type=int, default=52000, help='Beam base port of the test host; pick free local ports')
parser.add_argument('--client-command', help='JSON array printing a client configuration instead of the Windows code, '
                    'with {id} and {peers} placeholders (Android: com.limelight.beam.BeamIdToml)')
args = parser.parse_args()
CLIENT_COMMAND = json.loads(args.client_command) if args.client_command else None
CORE = args.easytier / 'easytier-core.exe'
CLI = args.easytier / 'easytier-cli.exe'
TOOL = args.tool
RUN = args.work.resolve()
# Only a fresh folder under the temporary directory: test keys and logs stay disposable.
assert RUN.is_relative_to(Path(tempfile.gettempdir()).resolve()) or RUN.is_relative_to(Path('C:/Temp')), RUN
assert not RUN.exists() or not any(RUN.iterdir()), 'Use an empty work folder'
ID, OTHER, BASE = '482913557', '482913558', args.base
external = subprocess.run([str(TOOL), ID, 'external', 'tcp://127.0.0.1:52050', str(BASE), '0'],
                          check=True, capture_output=True, text=True).stdout
exported = tomllib.loads(external)
assert exported['hostname'] == 'Beam-Moonlight' and exported['dhcp'] is True and 'ipv4' not in exported
assert exported['routes'] and 'acl' not in exported and 'network_identity' in exported
print('PASS External ID configuration parses as TOML: one hostname, DHCP, no client ACL', flush=True)
HOST_IP = '10.200.122.1'
results, processes = [], []


def check(ok, text):
    results.append((bool(ok), text))
    print(('PASS ' if ok else 'FAIL ') + text, flush=True)


def free_port(kind=socket.SOCK_STREAM):
    with socket.socket(socket.AF_INET, kind) as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


def beam_toml(identity, role, peer, listener):
    if role == 'client' and CLIENT_COMMAND:
        command = [part.replace('{id}', f'{identity}:{BASE}').replace('{peers}', peer) for part in CLIENT_COMMAND]
    else:
        command = [str(TOOL), identity, role, peer, str(BASE), '0']
    text = subprocess.run(command, check=True, capture_output=True, text=True).stdout
    lines = []
    for line in text.splitlines():
        if line.startswith('listeners = '):
            line = f'listeners = ["tcp://127.0.0.1:{listener}"]'
        lines.append(line)
        if line == '[flags]':
            # Loopback test only: no adapter, sockets not bound to a physical interface.
            lines += [flag for flag in ('no_tun = true', 'bind_device = false') if '\n' + flag.split(' =')[0] + ' =' not in text]
    return '\n'.join(lines) + '\n'


def start(name, config):
    folder = RUN / name; folder.mkdir(parents=True, exist_ok=True)
    (folder / 'core.toml').write_text(config, encoding='utf-8')
    rpc = free_port()
    log = (folder / 'core.log').open('wb')
    process = subprocess.Popen([str(CORE), '--disable-env-parsing', '--config-file', str(folder / 'core.toml'),
                                '--rpc-portal', f'127.0.0.1:{rpc}', '--stun-servers', '--stun-servers-v6'],
                               stdout=log, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
    processes.append(process)
    return rpc


def cli(rpc, *args):
    out = subprocess.run([str(CLI), '--rpc-portal', f'127.0.0.1:{rpc}', '--output', 'json', *args],
                         capture_output=True, text=True, timeout=10)
    try: return json.loads(out.stdout) if out.returncode == 0 and out.stdout.strip() else None
    except ValueError: return out.stdout  # commands such as "port-forward add" print plain text


def peers(rpc):
    return cli(rpc, 'peer') or []


def wait(predicate, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        value = predicate()
        if value: return value
        time.sleep(.5)
    return None


def serve(port, banner):
    server = socket.socket(); server.bind(('127.0.0.1', port)); server.listen(4); server.settimeout(.5)
    def loop():
        while not stop.is_set():
            try: connection, _ = server.accept()
            except OSError: continue
            with connection: connection.sendall(banner)
        server.close()
    threading.Thread(target=loop, daemon=True).start()


def fetch(port):
    try:
        with socket.create_connection(('127.0.0.1', port), timeout=3) as s:
            s.settimeout(4); return s.recv(64)
    except OSError:
        return b''


def serve_udp(port):
    server = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    server.bind(('127.0.0.1', port)); server.settimeout(.5)
    def loop():
        while not stop.is_set():
            try: payload, address = server.recvfrom(1024)
            except OSError: continue
            server.sendto(payload, address)
        server.close()
    threading.Thread(target=loop, daemon=True).start()


def fetch_udp(port):
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.settimeout(2); s.sendto(b'BEAM-UDP', ('127.0.0.1', port))
            return s.recv(64)
    except OSError:
        return b''


def acl_counts(rpc):
    stats = cli(rpc, 'acl', 'stats') or {}
    return stats


stop = threading.Event()
try:
    RUN.mkdir(parents=True, exist_ok=True)
    common = free_port()
    start('common', f'instance_name = "common"\nlisteners = ["tcp://127.0.0.1:{common}"]\n'
                    f'[network_identity]\nnetwork_name = "beam-test-common-{time.time_ns()}"\nnetwork_secret = "common"\n'
                    '[flags]\nno_tun = true\nbind_device = false\n')
    peer = f'tcp://127.0.0.1:{common}'
    host_config = beam_toml(ID, 'host', peer, free_port())
    check('name = "beam_host"' in host_config and f'ipv4 = "{HOST_IP}/24"' in host_config, 'Host configuration is derived from the Beam ID')
    host = start('host', host_config)
    forward_ok, forward_web, forward_smb = free_port(), free_port(), free_port()
    client_config = beam_toml(ID, 'client', peer, free_port()) + (
        f'[[port_forward]]\nbind_addr = "127.0.0.1:{forward_ok}"\ndst_addr = "{HOST_IP}:{BASE - 5}"\nproto = "tcp"\n'
        f'[[port_forward]]\nbind_addr = "127.0.0.1:{forward_web}"\ndst_addr = "{HOST_IP}:{BASE + 1}"\nproto = "tcp"\n'
        f'[[port_forward]]\nbind_addr = "127.0.0.1:{forward_smb}"\ndst_addr = "{HOST_IP}:{BASE + 50}"\nproto = "tcp"\n')
    client = start('client', client_config)
    stranger = start('stranger', beam_toml(OTHER, 'client', peer, free_port()))

    found = wait(lambda: next((p for p in peers(client) if p.get('ipv4') == HOST_IP), None), 45)
    check(found, f'A client that knows only the ID finds the host through a common node ({(found or {}).get("cost")})')
    host_names = wait(lambda: [p.get('hostname') for p in peers(host) if p.get('hostname') == 'Beam-Client'], 20)
    check(found and found.get('hostname') == 'Beam' and host_names, 'Members see neutral names, not computer names')
    check(not any(p.get('ipv4') == HOST_IP for p in peers(stranger)), 'A node with another ID does not see the host')
    check(not any(p.get('ipv4', '').startswith('10.200.122.') and p.get('cost') != 'Local' for p in peers(stranger)),
          'A node with another ID sees no member of this network')

    # Local services the host's no-TUN TCP proxy reaches: a stream port and the web panel port.
    serve(BASE - 5, b'BEAM-HTTPS'); serve(BASE + 1, b'WEB-PANEL'); serve(BASE + 50, b'OTHER')
    before = acl_counts(host)
    stream = wait(lambda: fetch(forward_ok), 20)
    check(stream == b'BEAM-HTTPS', f'Stream port through the host filter: {stream!r}')
    check(fetch(forward_web) == b'', 'Web panel port is dropped by the host filter')
    check(fetch(forward_smb) == b'', 'Any other host port is dropped')
    serve_udp(BASE + 9)
    forward_udp = free_port(socket.SOCK_DGRAM)
    cli(client, 'port-forward', 'add', 'udp', f'127.0.0.1:{forward_udp}', f'{HOST_IP}:{BASE + 9}')
    check(wait(lambda: fetch_udp(forward_udp), 20) == b'BEAM-UDP',
          'UDP stream replies pass client default-drop via outbound tuple tracking')
    # A member may select a different private source subnet manually. It must not
    # bypass the server's ID password/encryption policy, which marks the ID subnet.
    foreign_forward = free_port()
    foreign_config = beam_toml(ID, 'client', peer, free_port()).replace(
        'ipv4 = "10.200.122.0/24"', 'ipv4 = "10.250.1.2/24"').replace('dhcp = true', 'dhcp = false')
    foreign_config += f'[[port_forward]]\nbind_addr = "127.0.0.1:{foreign_forward}"\ndst_addr = "{HOST_IP}:{BASE - 5}"\nproto = "tcp"\n'
    foreign = start('foreign-source', foreign_config)
    foreign_process = processes[-1]
    check(wait(lambda: any(p.get('ipv4') == '10.250.1.2' for p in peers(host)), 30),
          'Control: an ID member can advertise a source outside the host subnet')
    check(fetch(foreign_forward) == b'', 'A different source subnet cannot bypass ID password/encryption policy')
    # Distributed EasyTier DHCP may follow a member's different subnet. End this
    # deliberate malformed-node test before checking the normal client topology.
    foreign_process.kill(); foreign_process.wait(timeout=10); processes.remove(foreign_process)
    wait(lambda: not any(p.get('ipv4') == '10.250.1.2' for p in peers(host)), 30)
    after = acl_counts(host)
    (RUN / 'host-acl.json').write_text(json.dumps({'before': before, 'after': after}, indent=1), encoding='utf-8')
    text = json.dumps(after)
    check('beam_stream_tcp' in text and 'beam_stream_udp' in text and 'ping' in text, 'Host ACL rules are loaded by EasyTier')
    print('host acl stats:', json.dumps(after)[:1500])

    # The client filter: nobody may open connections to a Beam client, neither the host
    # (random source port) nor another member who knows the same ID.
    member = start('member', beam_toml(ID, 'client', peer, free_port()))
    client_ip = wait(lambda: next((p.get('ipv4') for p in peers(client) if p.get('cost') == 'Local' and
                                  p.get('ipv4', '').startswith('10.200.122.') and not p['ipv4'].endswith('.0')), None), 45)
    check((peers(client) or [{}])[0].get('cost') == 'Local', 'The pinned CLI reports its local adapter in the first row')
    check(client_ip and wait(lambda: any(p.get('ipv4') == client_ip for p in peers(host)), 30),
          'The client DHCP converges to the host subnet and the host sees that address')
    members = wait(lambda: [p for p in peers(member) if p.get('ipv4') == HOST_IP], 45)
    member_ip = wait(lambda: next((p.get('ipv4') for p in peers(member) if p.get('cost') == 'Local' and
                                  p.get('ipv4', '').startswith('10.200.122.') and not p['ipv4'].endswith('.0')), None), 45)
    check(client_ip and member_ip and members, f'A second client with the same ID joins ({client_ip}, {member_ip})')
    serve(BASE + 60, b'CLIENT-SERVICE')
    # Positive control: the same service behind a client node without Beam's filter is reachable.
    plain = start('unfiltered', beam_toml(ID, 'client', peer, free_port()).split('[[acl.acl_v1.chains]]')[0])
    plain_ip = wait(lambda: next((p.get('ipv4') for p in peers(plain) if p.get('cost') == 'Local' and p.get('ipv4') and not p['ipv4'].endswith('.0')), None), 30)
    to_plain = free_port()
    wait(lambda: any(p.get('ipv4') == plain_ip for p in peers(member)), 45)
    cli(member, 'port-forward', 'add', 'tcp', f'127.0.0.1:{to_plain}', f'{plain_ip}:{BASE + 60}')
    control = wait(lambda: fetch(to_plain), 20)
    check(control == b'CLIENT-SERVICE', f'Control: an unfiltered member is reachable ({plain_ip}, {control!r})')
    to_client_from_host, to_client_from_member, member_to_host = free_port(), free_port(), free_port()
    cli(host, 'port-forward', 'add', 'tcp', f'127.0.0.1:{to_client_from_host}', f'{client_ip}:{BASE + 60}')
    cli(member, 'port-forward', 'add', 'tcp', f'127.0.0.1:{to_client_from_member}', f'{client_ip}:{BASE + 60}')
    cli(member, 'port-forward', 'add', 'tcp', f'127.0.0.1:{member_to_host}', f'{HOST_IP}:{BASE - 5}')
    reached = wait(lambda: fetch(member_to_host), 20)
    check(reached == b'BEAM-HTTPS', 'Another member reaches only the host sign-in port (Beam password still applies)')
    check(fetch(to_client_from_host) == b'' and fetch(to_client_from_member) == b'', 'Neither the host nor another member can connect to a client')
    client_stats = acl_counts(client)
    check(not client_stats.get('rules') and client_stats.get('global', {}).get('InboundPacketsDropped', 0) > 0
          and 'name = "beam_client"' in client_config and 'source_ports' not in client_config,
          'Client default-drop chain has no broad source-port allow rules; established replies passed above')
finally:
    stop.set()
    for process in processes:
        process.kill()
    for process in processes:
        process.wait(timeout=10)

failed = [text for ok, text in results if not ok]
print(f'{len(results) - len(failed)}/{len(results)} checks passed')
sys.exit(1 if failed else 0)
