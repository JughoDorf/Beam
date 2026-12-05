"""Verify the Rust host lifecycle on an isolated Windows Fixture."""

import argparse
import json
import os
import secrets
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "client/tests/perf"))
from run_scenarios import Fixture


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--root", type=Path, required=True, help="Disposable C:/Temp/beam2-* fixture root")
parser.add_argument("--variant", required=True)
parser.add_argument("--client", type=Path, required=True, help="Path to the extracted Rust client")
options = parser.parse_args()
if not __debug__:
    parser.error("Run without Python optimization to keep fixture checks enabled")
root = options.root.resolve()
fixture = Fixture(root, options.variant)
client_exe = options.client.resolve(strict=True)
server_config = fixture.server_exe.parent / "config/sunshine.conf"
settings = {}
for line in server_config.read_text(encoding="utf-8-sig").splitlines():
    key, separator, value = line.partition("=")
    if separator:
        settings[key.strip()] = value.strip()
required = dict(port="47000", moonlight_compatibility_port="47100", address_family="both",
                keyboard="disabled", mouse="disabled", controller="disabled",
                upnp="disabled", enable_discovery="disabled", system_tray="disabled",
                dd_configuration_option="disabled", install_steam_audio_drivers="disabled")
assert all(settings.get(key) == value for key, value in required.items()), "Use the isolated test configuration"

env = os.environ.copy()
env.update(PATH=str(client_exe.parent) + r";C:\Windows\System32;C:\Windows",
           ProgramData=str(root / "lifecycle-profile-data"), SDL_AUDIODRIVER="dummy")
os.environ["ProgramData"] = env["ProgramData"]

def open_port(port):
    with socket.socket() as sock:
        sock.settimeout(.3)
        return sock.connect_ex(("127.0.0.1", port)) == 0

def assert_closed(ports):
    assert all(not open_port(p) for p in ports), "listener survived shutdown"

def start(tag):
    process = fixture.start_server(tag)
    for port in (47000, 47021):
        deadline = time.monotonic() + 4
        while not open_port(port) and process.poll() is None and time.monotonic() < deadline:
            time.sleep(.1)
        assert open_port(port), f"listener {port} did not start"
    with urllib.request.urlopen("http://127.0.0.1:47000/serverinfo", timeout=2) as reply:
        assert reply.status == 200 and b"Beam-perf-fixture" in reply.read()
    return process

def quit(server, tag):
    started = time.monotonic()
    try:
        fixture.web("/api/quit", method="POST")
    except OSError:
        pass
    code = server.wait(timeout=5)
    elapsed = time.monotonic() - started
    assert code in (0, 1115) and elapsed < 5, (code, elapsed)
    assert_closed((46995, 47000, 47001, 47021))
    logs = (fixture.dir / f"server-{tag}.log").read_text(encoding="utf-8", errors="replace")
    assert "Requested quit from config page!" in logs and "Interrupt handler called" in logs
    assert "forcing shutdown" not in logs
    print(f"PASS {tag}: exited with {code} in {elapsed:.2f}s, all four TCP listeners released", flush=True)

try:
    assert_closed((46995, 47000, 47001, 47021))
    client_version = subprocess.check_output([str(client_exe), "--version"], env=env, timeout=8)
    version = client_version.split()[-1]
    cli = subprocess.run([str(fixture.server_exe), "--version"], cwd=fixture.server_exe.parent,
                         env=env, capture_output=True, check=True, timeout=8)
    assert b"Beam version: " + version + b" commit:" in cli.stdout, "client/server version mismatch"
    assert_closed((46995, 47000, 47001, 47021))
    print("PASS --version exits without starting services", flush=True)

    tag = "lifecycle-idle"
    quit(start(tag), tag)

    collisions = {
        47000: "Couldn't start http server on ports",
        47001: "Couldn't start Configuration HTTPS server",
        47021: "Couldn't bind RTSP server to port",
    }
    for port, diagnostic in collisions.items():
        with socket.socket(socket.AF_INET6) as conflict:
            conflict.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
            conflict.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
            conflict.bind(("::", port))
            conflict.listen(1)
            started = time.monotonic()
            server_log = fixture.dir / f"server-collision-{port}.log"
            with server_log.open("wb") as output:
                server = subprocess.Popen([str(fixture.server_exe)], cwd=fixture.server_exe.parent,
                                          env=env, stdout=output, stderr=output)
            fixture.processes.append(server)
            code = server.wait(timeout=12)
            elapsed = time.monotonic() - started
            message = server_log.read_text(encoding="utf-8", errors="replace")
            assert diagnostic in message, f"missing bind diagnostic for port {port}"
            assert code in (-1, 4294967295), (port, code)
            assert_closed(p for p in (46995, 47000, 47001, 47021) if p != port)
            print(f"PASS occupied port {port}: exit {code} in {elapsed:.2f}s, partial startup cleaned up", flush=True)
        assert_closed((46995, 47000, 47001, 47021))


    tag = "lifecycle-stream"
    server = start(tag)
    with tempfile.TemporaryDirectory(dir=fixture.dir, prefix="lifecycle-profile-") as directory:
        env["LOCALAPPDATA"] = directory
        profile = Path(directory) / "host.beamprofile"
        name, password = "runtest-" + secrets.token_hex(4), secrets.token_urlsafe(21)
        code, _, body = fixture.web("/api/beam/users", dict(name=name, password=password,
            control=False, gamepad=False, drawing=False, enabled=True, silent=True, displays=[]))
        assert code == 200 and json.loads(body)["status"]
        def cli(*args, secret=None):
            result = subprocess.run([str(client_exe), *map(str, args)], env=env,
                                    input=secret, capture_output=True, encoding="utf-8",
                                    errors="replace", timeout=20, creationflags=subprocess.CREATE_NO_WINDOW)
            assert result.returncode == 0, "pair/apps failed: " + result.stderr[:400]
            return result.stdout
        cli("pair", "127.0.0.1:47000", name, profile, "--password-stdin", secret=password + "\n")
        apps = cli("apps", "Beam-perf-fixture", "--profile", profile)
        screen = next(line.split()[0] for line in apps.splitlines() if line.split() and line.split()[0].isdigit())
        with (fixture.dir / "client-lifecycle-stream.log").open("wb") as output:
            client = subprocess.Popen([str(client_exe), "view", "Beam-perf-fixture", screen,
                "--profile", str(profile), "--size", "1280x720", "--fps", "60",
                "--bitrate", "9000", "--codec", "h264", "--seconds", "25"],
                env=env, stdout=output, stderr=output, creationflags=subprocess.CREATE_NO_WINDOW)
        fixture.processes.append(client)
        deadline = time.monotonic() + 12
        while fixture.sessions() != 1 and client.poll() is None and time.monotonic() < deadline:
            time.sleep(.15)
        assert fixture.sessions() == 1, "stream was not active"
        time.sleep(2)
        quit(server, tag)
        client.wait(timeout=5)
        logs = (fixture.dir / "client-lifecycle-stream.log").read_text(encoding="utf-8", errors="replace")
        assert "connection ended (0)" in logs or client.returncode == 0, logs[-500:]
        print("PASS active client handled server shutdown", flush=True)
    tag = "lifecycle-recovery"
    quit(start(tag), tag)
finally:
    fixture.stop_all()



