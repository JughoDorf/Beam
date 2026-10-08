"""Load an actual API-exported TOML and obtain DHCP from a loopback server.

Run after easytier.py with BEAM_TEST_ROOT and BEAM_EASYTIER_MODULE pointing to
the pinned runtime. Both peers use no_tun and disable NAT probes: this test
never creates an adapter, changes routes, accesses installed profiles or uses
public relays. It verifies native configuration and peering, not iOS video.
"""
from pathlib import Path
import ipaddress, json, os, socket, subprocess, tempfile, time, tomllib

root = Path(os.environ['BEAM_TEST_ROOT']).resolve()
assert root.is_relative_to(Path('C:/Temp')) and root.name.startswith('beam2-')
module = Path(os.environ['BEAM_EASYTIER_MODULE']).resolve()
core, cli = module/'easytier-core.exe', module/'easytier-cli.exe'
exported = (root/'external-client.toml').read_text(encoding='utf-8')
config = tomllib.loads(exported)
assert config['dhcp'] and 'ipv4' not in config and len(config['peer']) >= 1
network = ipaddress.ip_network(config['routes'][0])
identity = config['network_identity']

def port(kind):
    with socket.socket(socket.AF_INET, kind) as probe:
        probe.bind(('127.0.0.1', 0))
        return probe.getsockname()[1]

udp_port, server_rpc, client_rpc = port(socket.SOCK_DGRAM), port(socket.SOCK_STREAM), port(socket.SOCK_STREAM)
server_ip = str(network.network_address + 1)
server_config = 'instance_name = "BeamExternalTestServer"\nipv4 = "'+server_ip+'/24"\ndhcp = false\nlisteners = ["udp://127.0.0.1:'+str(udp_port)+'"]\n'
server_config += '[network_identity]\nnetwork_name = "'+identity['network_name']+'"\nnetwork_secret = "'+identity['network_secret']+'"\n'
server_config += '[flags]\nno_tun = true\nbind_device = false\nenable_encryption = true\ndisable_upnp = true\ndisable_udp_hole_punching = true\ndisable_tcp_hole_punching = true\nrelay_network_whitelist = ""\n'
# Keep the complete exported client policy; substitute loopback bootstrap only.
for peer in config['peer']:
    exported = exported.replace('uri = "'+peer['uri']+'"', 'uri = "udp://127.0.0.1:'+str(udp_port)+'"')
exported += '\nno_tun = true\nbind_device = false\ndisable_udp_hole_punching = true\ndisable_tcp_hole_punching = true\n'
folder = Path(tempfile.mkdtemp(prefix='external-native-', dir=root))
(folder/'server.toml').write_text(server_config, encoding='utf-8')
(folder/'client.toml').write_text(exported, encoding='utf-8')
processes = []
try:
    for name, rpc in [('server', server_rpc), ('client', client_rpc)]:
        with (folder/(name+'.log')).open('wb') as log:
            processes.append(subprocess.Popen([str(core), '-c', str(folder/(name+'.toml')), '--rpc-portal', '127.0.0.1:'+str(rpc)],
                                             cwd=module, stdout=log, stderr=log, creationflags=subprocess.CREATE_NO_WINDOW))
    deadline = time.monotonic() + 35
    address = None
    while time.monotonic() < deadline:
        assert all(process.poll() is None for process in processes), 'Native core exited before DHCP'
        result = subprocess.run([str(cli), '-p', '127.0.0.1:'+str(client_rpc), '-o', 'json', 'node', 'info'],
                                capture_output=True, text=True, timeout=5, creationflags=subprocess.CREATE_NO_WINDOW)
        if result.returncode == 0:
            info = json.loads(result.stdout)
            candidate = info.get('ipv4_addr')
            if isinstance(candidate, str) and candidate:
                address = candidate.split('/')[0]
                if ipaddress.ip_address(address) in network and address != server_ip: break
        time.sleep(.25)
    else: raise AssertionError('Exported DHCP client did not join the server subnet')
    peers = subprocess.run([str(cli), '-p', '127.0.0.1:'+str(client_rpc), '-o', 'json', 'peer'],
                           capture_output=True, text=True, timeout=5, check=True, creationflags=subprocess.CREATE_NO_WINDOW)
    routes = json.loads(peers.stdout)
    assert any(peer.get('ipv4') == server_ip and peer.get('cost') == 'p2p' for peer in routes), 'No direct route to fixture server'
    result = {'passed': True, 'configuration_source': 'actual Beam export API', 'client_ipv4': address, 'server_ipv4': server_ip,
              'dhcp': True, 'encrypted_native_peering': True, 'no_tun': True, 'system_routes_changed': False, 'physical_ios_tested': False}
    output = os.environ.get('BEAM_EASYTIER_EXTERNAL_RESULTS')
    if output: Path(output).write_text(json.dumps(result, indent=2), encoding='utf-8')
    print('PASS: actual exported TOML loaded by EasyTier; DHCP address and encrypted direct peer established without TUN', flush=True)
finally:
    for process in processes:
        if process.poll() is None:
            process.terminate(); process.wait(10)
