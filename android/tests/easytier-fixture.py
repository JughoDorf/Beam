"""Isolated CI VPN gateway and TCP/UDP echoes. Uses no Beam accounts or real profile."""
import hashlib, os, signal, socket, subprocess, sys, threading, time, urllib.request, zipfile
from pathlib import Path

assert os.name == 'posix' and os.environ.get('CI') == 'true', 'Run only on the isolated Linux CI runner'
folder = Path(os.environ['RUNNER_TEMP'])/'beam-easytier-fixture'
folder.mkdir(exist_ok=True)
archive = folder/'runtime.zip'
if not archive.exists():
    with urllib.request.urlopen('https://github.com/EasyTier/EasyTier/releases/download/v2.6.4/easytier-linux-x86_64-v2.6.4.zip', timeout=90) as response:
        archive.write_bytes(response.read(32 * 1024 * 1024))
assert hashlib.sha256(archive.read_bytes()).hexdigest() == '61b659eaedba658fa66fe47d17e1426cdd77e5d02fa15fed447bb4357c09dfd6'
core = folder/'easytier-core'
with zipfile.ZipFile(archive) as z:
    core.write_bytes(z.read('easytier-linux-x86_64/easytier-core'))
core.chmod(0o755)
config = folder/'gateway.toml'
config.write_text('''instance_name = "Beam fixture"
ipv4 = "10.213.91.1/24"
dhcp = false
listeners = ["udp://127.0.0.1:21110", "tcp://127.0.0.1:21110"]
[network_identity]
network_name = "beam-''' + 'a'*32 + '''"
network_secret = "''' + 'b'*64 + '''"
[flags]
dev_name = "BeamCiFixture"
enable_encryption = true
default_protocol = "udp"
disable_upnp = true
relay_network_whitelist = ""
mtu = 1380
''')
config.chmod(0o600)
subprocess.run(['sudo', '-n', 'install', '-d', '/dev/net'], check=True)
if not Path('/dev/net/tun').exists(): subprocess.run(['sudo', '-n', 'mknod', '/dev/net/tun', 'c', '10', '200'], check=True)
stopping = threading.Event()
def vpn_client(address):
    # Emulator NAT could otherwise reach the host's TUN address directly.
    # Only echo traffic originating inside the encrypted Beam subnet.
    parts = address[0].split('.')
    return len(parts)==4 and parts[:3]==['10','213','91'] and parts[3].isdigit() and 2<=int(parts[3])<=254
def stop(*_): raise SystemExit(0)
signal.signal(signal.SIGTERM, stop)
signal.signal(signal.SIGINT, stop)
def echo(kind, port):
    with socket.socket(socket.AF_INET, kind) as sock:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind(('10.213.91.1', port)); sock.settimeout(.5)
        if kind == socket.SOCK_STREAM: sock.listen()
        while not stopping.is_set():
            try:
                if kind == socket.SOCK_DGRAM:
                    data, address = sock.recvfrom(2048)
                    if not vpn_client(address):
                        print('REJECT: UDP bypassed the VPN', flush=True); continue
                    sock.sendto(data, address)
                else:
                    connection, address = sock.accept()
                    with connection:
                        if not vpn_client(address):
                            print('REJECT: TCP bypassed the VPN', flush=True); continue
                        print('Fixture TCP VPN client:', address[0], flush=True)
                        connection.settimeout(5)
                        while data := connection.recv(65536):
                            connection.sendall(data)
                            print('Fixture TCP echo bytes:', len(data), flush=True)
            except (socket.timeout, ConnectionResetError, BrokenPipeError): continue

with (folder/'gateway.log').open('wb') as log:
    gateway = subprocess.Popen(['sudo', '-n', str(core), '--disable-env-parsing', '--config-file', str(config), '--rpc-portal', '127.0.0.1:21888'], stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
    try:
        for _ in range(100):
            if gateway.poll() is not None: raise RuntimeError('Fixture gateway failed')
            test = socket.socket()
            try: test.bind(('10.213.91.1', 0)); break
            except OSError: time.sleep(.1)
            finally: test.close()
        else: raise RuntimeError('Fixture TUN address was not assigned')
        for kind, port in [(socket.SOCK_STREAM, 21111), (socket.SOCK_DGRAM, 21112)]:
            threading.Thread(target=echo, args=(kind, port), daemon=True).start()
        (folder/'ready').write_text('ready')
        while gateway.poll() is None: time.sleep(.2)
        raise RuntimeError('Fixture gateway stopped unexpectedly')
    finally:
        stopping.set()
        subprocess.run(['sudo', '-n', 'kill', '--', '-'+str(gateway.pid)], check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try: gateway.wait(5)
        except subprocess.TimeoutExpired: subprocess.run(['sudo', '-n', 'kill', '-KILL', '--', '-'+str(gateway.pid)], check=False)
