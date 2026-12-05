"""Exercise the Windows Rust binaries over real TCP/TLS using disposable RSA identities."""

import argparse
from contextlib import closing, contextmanager
import http.client
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
import re
import socket
import ssl
import subprocess
import tempfile
import threading
from time import monotonic
from urllib.parse import urlsplit


CLIENT_ID = "123abc"  # A legacy Qt ID can be shorter than 16 digits.


def identity(openssl, folder, name):
    cert = folder / f"{name}.pem"
    key = folder / f"{name}-key.pem"
    subprocess.run(
        [openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-sha256",
         "-days", "2", "-subj", f"/CN={name}", "-addext", f"subjectAltName=DNS:{name}",
         "-out", str(cert), "-keyout", str(key)],
        capture_output=True, check=True, timeout=15,
    )
    return cert, key


def invoke(executable, *args):
    return subprocess.run(
        [str(executable), *map(str, args)], capture_output=True,
        encoding="utf-8", errors="replace", timeout=10,
    )


@contextmanager
def launch(executable, *args):
    with subprocess.Popen(
        [str(executable), *map(str, args)], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        encoding="utf-8", errors="replace",
    ) as process:
        try:
            watchdog = threading.Timer(10, process.kill)
            watchdog.start()
            try:
                endpoint = process.stdout.readline().strip()
            finally:
                watchdog.cancel()
            assert re.fullmatch(r"https?://127\.0\.0\.1:\d+/serverinfo", endpoint), endpoint
            yield urlsplit(endpoint)
        finally:
            if process.poll() is None:
                process.terminate()
            process.wait(timeout=5)


class OpenSslFixture(BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.requests.append(self.path)
        if self.path == f"/serverinfo?uniqueid={CLIENT_ID}":
            xml = (
                '<root status_code="200"><hostname>OpenSSL fixture</hostname>'
                f'<uniqueid>fixture-host</uniqueid><PairStatus>{self.server.pair_status}</PairStatus>'
                '</root>'
            )
        elif self.path == f"/applist?uniqueid={CLIENT_ID}" and self.server.app_list:
            xml = self.server.app_list
        else:
            self.send_error(404)
            return
        body = xml.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Length", str(len(body) + self.server.missing_bytes))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_):
        pass


@contextmanager
def openssl_fixture(server_identity, client_cert, pair_status, missing_bytes=0, app_list=None, requests=None):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = context.maximum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(*server_identity)
    context.load_verify_locations(cafile=str(client_cert))
    context.verify_mode = ssl.CERT_REQUIRED
    with HTTPServer(("127.0.0.1", 0), OpenSslFixture) as server:
        server.pair_status = pair_status
        server.missing_bytes = missing_bytes
        server.app_list = app_list
        server.requests = [] if requests is None else requests
        server.socket = context.wrap_socket(server.socket, server_side=True)
        worker = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05})
        worker.start()
        try:
            yield f"127.0.0.1:{server.server_port}"
        finally:
            server.shutdown()
            worker.join(timeout=5)


def paired_check(client, endpoint, pin, client_cert, client_key):
    return invoke(client, "paired", endpoint, pin, client_cert, client_key, CLIENT_ID)


def qt_pem(path):
    encoded = path.read_text(encoding="ascii").replace("\n", r"\n")
    return f'"@ByteArray({encoded})"'


def test_saved_profile(client, server, server_cert, server_key, client_cert, client_key, folder):
    profile = folder / "Beam.ini"
    display_name = "Тест, рабочий ПК"
    # A stalled peer accepts TCP and never responds to the TLS handshake.
    with socket.socket() as stalled, launch(
        server, "paired", display_name, "host-id", server_cert, server_key, client_cert, 0,
    ) as endpoint:
        stalled.bind(("127.0.0.1", 0))
        stalled.listen()
        primary = stalled.getsockname()[1]
        profile.write_text(
            f"[General]\nuniqueid={CLIENT_ID}\ncertificate={qt_pem(client_cert)}\nkey={qt_pem(client_key)}\n"
            "[hosts]\nsize=1\n1\\uuid=stale-primary\n1\\hostname=stale-primary\n"
            "[hostsbackup]\nsize=2\n1\\uuid=host-id\n"
            f'1\\hostname="{display_name}"\n1\\srvcert={qt_pem(server_cert)}\n'
            f"1\\localaddress=127.0.0.1\n1\\localport={primary + 5}\n"
            f"1\\manualaddress=127.0.0.1\n1\\manualport={endpoint.port + 5}\n"
            "2\\uuid=unpaired-id\n2\\hostname=Unpaired\n2\\srvcert=@ByteArray()\n",
            encoding="utf-8",
        )
        before = profile.read_bytes()
        listing = invoke(client, "profiles", "--ini", profile)
        assert listing.returncode == 0 and display_name in listing.stdout, listing
        assert "Unpaired" in listing.stdout and "stale-primary" not in listing.stdout, listing
        assert "PRIVATE KEY" not in listing.stdout and "CERTIFICATE" not in listing.stdout, listing
        start = monotonic()
        result = invoke(client, "saved", display_name, "--ini", profile)
        elapsed = monotonic() - start
        assert result.returncode == 0 and endpoint.netloc in result.stdout, result
        assert elapsed < 2, f"backup route was blocked by the first route for {elapsed:.3f}s"
        assert profile.read_bytes() == before, "saved connection modified Beam.ini"
        print(f"PASS saved Qt profile, backup route selected in {elapsed * 1000:.0f} ms")

        mismatch = folder / "mismatch.ini"
        mismatch.write_text(
            before.decode("utf-8").replace("1\\uuid=host-id", "1\\uuid=other-id")
            .replace(f"1\\localport={primary + 5}", f"1\\localport={endpoint.port + 5}"),
            encoding="utf-8",
        )
        rejected = invoke(client, "saved", "other-id", "--ini", mismatch)
        assert rejected.returncode != 0 and "ID хоста изменился" in rejected.stderr, rejected

    app_list = (
        '<root status_code="200">'
        '<App><ID>21</ID><AppTitle>Monitor</AppTitle><BeamNumber>1</BeamNumber>'
        '<BeamName>Тестовый монитор</BeamName><BeamWidth>1920</BeamWidth>'
        '<BeamHeight>1080</BeamHeight><BeamRefresh>120</BeamRefresh><BeamPrimary>1</BeamPrimary></App>'
        '<App><ID>22</ID><AppTitle>Виртуальный</AppTitle><BeamVirtual>1</BeamVirtual></App>'
        '<App><ID>23</ID><AppTitle>Тестовая игра</AppTitle></App></root>'
    )
    requests = []
    with openssl_fixture((server_cert, server_key), client_cert, 1, app_list=app_list, requests=requests) as target:
        port = urlsplit(f"https://{target}").port + 5
        app_profile = (
            before.decode("utf-8").replace("1\\uuid=host-id", "1\\uuid=fixture-host")
            .replace(f"1\\localport={primary + 5}", f"1\\localport={port}")
            .replace(f"1\\manualport={endpoint.port + 5}", f"1\\manualport={port}")
        )
        profile.write_text(app_profile, encoding="utf-8")
        result = invoke(client, "apps", "fixture-host", "--ini", profile)
        assert result.returncode == 0 and "1920×1080 · 120 Гц" in result.stdout, result
        assert all(name in result.stdout for name in ["Тестовый монитор", "виртуальный экран", "Тестовая игра"]), result
        profile.write_text(app_profile.replace("1\\uuid=fixture-host", "1\\uuid=wrong-host"), encoding="utf-8")
        rejected = invoke(client, "apps", "wrong-host", "--ini", profile)
        assert rejected.returncode != 0 and not rejected.stdout, rejected
        assert requests == [
            f"/serverinfo?uniqueid={CLIENT_ID}",
            f"/applist?uniqueid={CLIENT_ID}",
            f"/serverinfo?uniqueid={CLIENT_ID}",
        ], requests
    print("PASS display and application list over authenticated saved route")


def test_transport(binaries, openssl, folder):
    client = binaries / "beam-rust-client.exe"
    server = binaries / "beam-rust-server.exe"
    server_cert, server_key = identity(openssl, folder, "fixture-server")
    client_cert, client_key = identity(openssl, folder, "fixture-client")
    other_cert, other_key = identity(openssl, folder, "unpaired-client")

    with launch(server, "Тест & <Beam>", "host-id", 0) as endpoint:
        result = invoke(client, endpoint.netloc)
        assert result.returncode == 0 and "Тест & <Beam>" in result.stdout, result
        with closing(http.client.HTTPConnection(endpoint.hostname, endpoint.port, timeout=3)) as connection:
            connection.request("GET", "/launch")
            assert connection.getresponse().status == 404
        with closing(http.client.HTTPConnection(endpoint.hostname, endpoint.port, timeout=3)) as connection:
            connection.request("POST", endpoint.path)
            assert connection.getresponse().status == 405

    with launch(server, "paired", "Тест & <Beam>", "host-id", server_cert, server_key, client_cert, 0) as endpoint:
        result = paired_check(client, endpoint.netloc, server_cert, client_cert, client_key)
        assert result.returncode == 0 and "Сопряжение подтверждено" in result.stdout, result
        assert "Тест & <Beam>" in result.stdout

        for pin, cert, key in [
            (other_cert, client_cert, client_key),  # Wrong server certificate.
            (server_cert, other_cert, other_key),   # An unpaired identity.
            (server_cert, client_cert, other_key),  # Public certificate without its key.
        ]:
            rejected = paired_check(client, endpoint.netloc, pin, cert, key)
            assert rejected.returncode != 0 and not rejected.stdout, rejected

        no_identity = ssl.create_default_context(cafile=str(server_cert))
        no_identity.check_hostname = False
        with closing(http.client.HTTPSConnection(endpoint.hostname, endpoint.port, context=no_identity, timeout=3)) as connection:
            try:
                connection.request("GET", f"{endpoint.path}?uniqueid={CLIENT_ID}")
                response = connection.getresponse()
            except (ssl.SSLError, ConnectionError, http.client.RemoteDisconnected):
                pass
            else:
                raise AssertionError(f"HTTPS accepted an unauthenticated client: {response.status}")

    for pair_status in (1, 0):
        with openssl_fixture((server_cert, server_key), client_cert, pair_status) as endpoint:
            result = paired_check(client, endpoint, server_cert, client_cert, client_key)
            if pair_status:
                assert result.returncode == 0 and "OpenSSL fixture" in result.stdout, result
            else:
                assert result.returncode != 0 and "не подтвердил сопряжение" in result.stderr, result
    with openssl_fixture((server_cert, server_key), client_cert, 1, missing_bytes=10) as endpoint:
        result = paired_check(client, endpoint, server_cert, client_cert, client_key)
        assert result.returncode != 0 and not result.stdout, result

    print("PASS HTTP discovery, Rust mutual TLS, OpenSSL TLS 1.2, certificate rejection, PairStatus and truncation")
    test_saved_profile(client, server, server_cert, server_key, client_cert, client_key, folder)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binaries", type=Path)
    parser.add_argument("--openssl", default="openssl")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="beam-paired-test-") as temp:
        test_transport(args.binaries.resolve(), args.openssl, Path(temp))


if __name__ == "__main__":
    main()
