"""Exercise Auto-Config over HTTPS with a disposable Windows Beam server.

Set BEAM_TEST_ROOT to a fresh copy under C:/Temp with server/beam-server.exe,
its DLLs and assets. The fixture owns localhost ports 47000/46995/47001.
"""
import json
from pathlib import Path
import socket
import subprocess

from moonlight_accounts import CONF, ROOT, SERVER, api, check, start, stop, web

SETTINGS = CONF / "sunshine.conf"
BACKUP = CONF / "sunshine.conf.beam-auto.previous"
PENDING = CONF / "sunshine.conf.beam-auto.pending"
FIRST = CONF / "sunshine.conf.beam-auto.first"
APPLYING = CONF / "sunshine.conf.beam-auto.applying"


def replace_server(process):
    stop(process)
    return start()


def status():
    return api("beam/auto-tune")["auto_config"]


def run():
    assert ROOT.is_relative_to(Path("C:/Temp")) and ROOT.name.startswith("beam2-"), (
        "Use an isolated test directory"
    )
    for port in (47000, 46995, 47001):
        with socket.socket() as sock:
            sock.settimeout(0.5)
            assert sock.connect_ex(("127.0.0.1", port)) != 0, f"Port {port} is already in use"
    assert not SETTINGS.exists(), "Use a clean fixture config directory"
    CONF.mkdir(exist_ok=True)
    original = (
        "sunshine_name = Beam-Auto-Config-Test\nport = 47000\n"
        "enable_discovery = disabled\nsystem_tray = disabled\nupnp = disabled\n"
        "dd_configuration_option = disabled\nmax_bitrate = 9500\n"
        "# Preserve this comment and every unrelated setting.\n"
    ).encode()
    SETTINGS.write_bytes(original)
    subprocess.run([str(SERVER), "--beam-defaults"], cwd=SERVER.parent, check=True, stdout=subprocess.DEVNULL)
    setup = ROOT / "setup.txt"
    setup.write_text("admin\nDisposable-Test-207\n", encoding="utf-16")
    subprocess.run([str(SERVER), "--beam-setup", str(setup)], cwd=SERVER.parent, check=True, stdout=subprocess.DEVNULL)
    check(FIRST.exists(), "New accounts schedule the automatic hardware probe")

    process = None
    try:
        process = start()
        check(web("/config")[0] == 200, "The local HTTPS configuration page opens")
        check(web("/api/beam/auto-tune", {}, auth=False)[0] in (401, 403), "Anonymous POST is rejected")
        restart = json.loads(web("/api/beam/auto-tune/restart", {})[2])
        check(not restart["status"] and process.poll() is None, "A restart requires a prepared profile")
        result = status()
        check(result["hardware"]["logical_processors"] > 0 and result["hardware"]["displays"],
              "The API inventories real processors and an active display")
        first = result["last_test"]
        check(first["state"] == "applied", f"First installation applied a profile: {first}")
        check(BACKUP.read_bytes() == original and original in SETTINGS.read_bytes(),
              "The first profile preserves a byte-for-byte backup and original settings")
        check(first["profile"]["bitrate_kbps"] == 9500, "The configured ceiling was respected")
        check(any(t["codec"] == "H.264" and t["frames"] >= 6 and t["worst_us"] > 0 for t in first["tests"]),
              "At least six real H.264 frames were encoded and measured")

        before = SETTINGS.read_bytes()
        manual = api("beam/auto-tune", {})
        check(manual["state"] == "pending" and SETTINGS.read_bytes() == before and PENDING.is_file(),
              "The authenticated request stages a profile while the live config stays intact")
        process = replace_server(process)
        check(status()["last_test"]["state"] == "applied" and not PENDING.exists(),
              "Restart confirmed the selected encoder and applied the candidate")

        before = SETTINGS.read_bytes()
        api("beam/auto-tune", {})
        staged = json.loads(PENDING.read_bytes())
        unsupported = next((t["encoder"] for t in staged["tests"] if t["codec"] == "H.264" and not t["passed"]), None)
        assert unsupported, "The rollback fixture requires one unsupported H.264 backend"
        backends = {"nvenc": 1, "quicksync": 2, "amdvce": 3, "software": 4}
        staged["profile"].update(backend=backends[unsupported], encoder=unsupported, codec_mask=1)
        PENDING.write_text(json.dumps(staged, ensure_ascii=False), encoding="utf-8")
        process = replace_server(process)
        check(status()["last_test"]["state"] == "rolled_back" and SETTINGS.read_bytes() == before,
              "An encoder failure on restart restored the previous working configuration")
        check(status()["active_encoder"] != unsupported and not PENDING.exists(),
              "The failed candidate is discarded and the previous encoder remains available")

        api("beam/auto-tune", {})
        PENDING.rename(APPLYING)
        process = replace_server(process)
        check(status()["last_test"]["state"] == "rolled_back" and SETTINGS.read_bytes() == before and not APPLYING.exists(),
              "A previous process crash during the encoder check cannot repeat the failed startup")

        api("beam/auto-tune", {})
        edited = before + b"\n# Manual edits after the smoke test\n"
        SETTINGS.write_bytes(edited)
        process = replace_server(process)
        check(status()["last_test"]["state"] == "rolled_back" and SETTINGS.read_bytes() == edited,
              "A staged profile cannot overwrite changes saved after the smoke test")
    finally:
        if process and process.poll() is None:
            stop(process)


if __name__ == "__main__":
    run()
