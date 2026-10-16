"""Data path stability of Beam's EasyTier module, loopback only (module 0.1.6 patch).

Two real easytier-core nodes without a virtual adapter: the client reaches the host over UDP and
TCP at the same time (both on 127.0.0.1), as EasyTier does over the internet after UDP and TCP
hole punching. Every second the host's read-only RPC reports which connection carries its
traffic to the client. Upstream forgot the choice every 5 s and took the momentary minimum
latency, so traffic moved between UDP and TCP; the patched module must stay on UDP.
It also prints the host's advertised interface addresses: other VPN adapters (Radmin VPN,
Hamachi...), Teredo, 6to4 and 169.254.x must not appear.

  python -I common/easytier/test_path_stability.py --easytier <folder with easytier-core/cli> --work C:/Temp/beam2-path-run
  (--expect-unstable for an unpatched module: reports the switching instead of failing)
"""
import argparse, ipaddress, json, secrets, subprocess, sys, tempfile, time
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--easytier', type=Path, required=True)
parser.add_argument('--work', type=Path, required=True)
parser.add_argument('--base', type=int, default=41310, help='free local ports: base..base+2')
parser.add_argument('--seconds', type=int, default=60)
parser.add_argument('--expect-unstable', action='store_true')
args = parser.parse_args()
RUN = args.work.resolve()
assert RUN.is_relative_to(Path(tempfile.gettempdir()).resolve()) or RUN.is_relative_to(Path('C:/Temp')), RUN
assert not RUN.exists() or not any(RUN.iterdir()), 'Use an empty work folder'
RUN.mkdir(parents=True, exist_ok=True)
CORE, CLI = args.easytier / 'easytier-core.exe', args.easytier / 'easytier-cli.exe'
NAME, SECRET = 'beam-path-' + secrets.token_hex(4), secrets.token_hex(16)
HOST_PORT, HOST_RPC, CLIENT_RPC = args.base, args.base + 1, args.base + 2


def config(name, ipv4, listeners, peers):
    text = (f'instance_name = "{name}"\nhostname = "{name}"\nipv4 = "{ipv4}/24"\ndhcp = false\n'
            f'listeners = {json.dumps(listeners)}\n'
            f'[network_identity]\nnetwork_name = "{NAME}"\nnetwork_secret = "{SECRET}"\n')
    text += ''.join(f'[[peer]]\nuri = "{uri}"\n' for uri in peers)
    text += '[flags]\nno_tun = true\nbind_device = false\nenable_encryption = true\ndisable_upnp = true\n'
    path = RUN / f'{name}.toml'
    path.write_text(text, encoding='utf-8')
    return path


def start(name, path, rpc):
    log = (RUN / f'{name}.log').open('wb')
    return subprocess.Popen([str(CORE), '--disable-env-parsing', '--config-file', str(path),
                             '--rpc-portal', f'127.0.0.1:{rpc}'], stdout=log, stderr=log,
                            creationflags=0x08000000)  # no console window


def cli(rpc, *command):
    result = subprocess.run([str(CLI), '-p', f'127.0.0.1:{rpc}', '-v', '-o', 'json', *command],
                            capture_output=True, text=True, timeout=10, creationflags=0x08000000)
    return json.loads(result.stdout) if result.returncode == 0 and result.stdout.strip() else None


def local_adapters():
    """Adapter friendly name -> IPv4 addresses (PowerShell, read-only)."""
    script = ('Get-NetIPAddress -AddressFamily IPv4 | ForEach-Object { $_.InterfaceAlias + "|" + $_.IPAddress }')
    output = subprocess.run(['powershell.exe', '-NoProfile', '-Command', script], capture_output=True,
                            text=True, timeout=30, creationflags=0x08000000).stdout
    adapters = {}
    for line in output.splitlines():
        if '|' in line:
            name, ip = line.rsplit('|', 1)
            adapters.setdefault(name.strip(), []).append(ip.strip())
    return adapters


def is_vpn(name):
    # Same markers as is_vpn_adapter_name() in beam-path-stability.patch.
    markers = ['vpn', 'radmin', 'hamachi', 'zerotier', 'tailscale', 'netbird', 'wireguard', 'wintun',
               'openvpn', 'tap-windows', 'amnezia', 'nordlynx', 'wt0', 'utun']
    return any(marker in name.lower() for marker in markers)


def client_conns():
    for item in cli(HOST_RPC, 'peer', 'list') or []:
        if item['route'].get('hostname') == 'client':
            peer = item['peer']
            default = peer.get('default_conn_id') or {}
            default = f"{default.get('part1', 0):08x}" if default.get('part1') else None
            conns = {c['conn_id'][:8]: c['tunnel']['tunnel_type'] for c in peer['conns'] if not c['is_closed']}
            return conns, default
    return {}, None


processes = []
try:
    host = config('host', '10.250.31.1', [f'udp://127.0.0.1:{HOST_PORT}', f'tcp://127.0.0.1:{HOST_PORT}'], [])
    client = config('client', '10.250.31.2', [], [f'udp://127.0.0.1:{HOST_PORT}', f'tcp://127.0.0.1:{HOST_PORT}'])
    processes.append(start('host', host, HOST_RPC))
    processes.append(start('client', client, CLIENT_RPC))
    deadline = time.monotonic() + 40
    while time.monotonic() < deadline and len(set(client_conns()[0].values())) < 2:
        time.sleep(1)
    conns, _ = client_conns()
    assert set(conns.values()) >= {'udp', 'tcp'}, f'expected UDP and TCP connections, got {conns}'
    print('Connections from host to client:', ', '.join(sorted(conns.values())), flush=True)

    ip_list = (cli(HOST_RPC, 'node') or {}).get('ip_list') or {}
    advertised = [str(ipaddress.IPv4Address(item['addr'])) for item in ip_list.get('interface_ipv4s', [])]
    # Interface addresses of other VPN adapters on this PC (Radmin VPN, Hamachi, ZeroTier...).
    vpn = [ip for name, ips in local_adapters().items() if is_vpn(name) for ip in ips]
    unwanted = [ip for ip in advertised if ip in vpn or ip.startswith('169.254.')]
    print('Advertised IPv4:', ', '.join(advertised) or 'none', flush=True)
    print('Other VPN adapters here:', ', '.join(vpn) or 'none', '; advertised by mistake:', unwanted or 'none', flush=True)

    samples, switches, last = [], 0, None
    for _ in range(args.seconds):
        conns, default = client_conns()
        kind = conns.get(default, 'none') if default else 'none'
        if kind != 'none':
            if last and kind != last:
                switches += 1
            last = kind
        samples.append(kind)
        time.sleep(1)
    share = {kind: samples.count(kind) for kind in sorted(set(samples))}
    print(f'Default connection over {args.seconds} s: {share}; UDP/TCP switches: {switches}', flush=True)
    stable = switches == 0 and samples.count('tcp') == 0 and not unwanted
    if args.expect_unstable:
        print('UNPATCHED MODULE:', 'stable here' if stable else 'switches between paths', flush=True)
    else:
        assert stable, 'traffic must stay on the UDP connection and no VPN/Teredo address may be advertised'
        print('PASS: traffic stays on UDP; no other VPN, Teredo, 6to4 or link-local address advertised', flush=True)
finally:
    for process in processes:
        process.terminate()
    for process in processes:
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()
