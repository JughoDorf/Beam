"""Verify the prepared app catalogue through the authenticated Windows launch API."""

import json
import os
from pathlib import Path
import shutil
import tempfile
import time

import moonlight_accounts as fixture


def main():
    assert fixture.ROOT.is_relative_to(Path("C:/Temp"))
    assert fixture.ROOT.name.startswith("beam2-") and fixture.SERVER.is_file()
    app_id = "12f09ea8-f7ab-4592-9b01-fbb37fc6c432"
    os.environ["BEAM_CATALOGUE_CHAIN"] = "base"

    with tempfile.TemporaryDirectory(dir=fixture.ROOT, prefix="launch-", ignore_cleanup_errors=True) as directory:
        work = Path(directory)
        bin_dir = work / "bin"
        bin_dir.mkdir()
        shutil.copyfile(Path(os.environ["SystemRoot"]) / "System32/cmd.exe",
                        bin_dir / "beam-catalogue-cmd.exe")
        shutil.copyfile(bin_dir / "beam-catalogue-cmd.exe", work / "beam working cmd.exe")
        variables = {
            "BEAM_CATALOGUE_CHAIN": "$(beam_catalogue_chain)-one",
            "BEAM_CATALOGUE_ROOT": directory,
            "BEAM_CATALOGUE_UNICODE": "Проверка среды",
            "Path": "$(pAtH);" + str(bin_dir),
        }
        app = {
            "uuid": app_id,
            "name": "Catalogue fixture",
            "working-dir": '"$(BEAM_CATALOGUE_ROOT)"',
            "prep-cmd": [{
                "do": "cmd.exe /d /c echo $(BeAm_CaTaLoGuE_ChAiN)-$$>prep.txt",
                "undo": "cmd.exe /d /c echo %BEAM_CATALOGUE_CHAIN%>undo.txt",
            }],
            "cmd": "beam-catalogue-cmd.exe /d /c echo %BEAM_CATALOGUE_CHAIN%>main.txt",
            "detached": ["cmd.exe /d /c echo $(BEAM_CATALOGUE_CHAIN)>detached.txt",
                         "cmd.exe /u /d /c echo %BEAM_CATALOGUE_UNICODE%>wide.txt"],
            "allow-client-commands": False,
        }
        apps_path = fixture.CONF / "apps.json"
        def write_catalogue(records):
            apps_path.write_text(json.dumps({"version": 2, "env": variables, "apps": records}),
                                 encoding="utf-8")

        def read_marker(name, encoding=None):
            path = work / name
            deadline = time.monotonic() + 6
            while time.monotonic() < deadline:
                try:
                    value = path.read_text(encoding=encoding).strip()
                    if value:
                        return value
                except FileNotFoundError:
                    pass
                time.sleep(.025)
            raise AssertionError(f"Missing command output: {name}")

        write_catalogue([app])
        server = fixture.start()
        try:
            executables = [
                "beam-catalogue-cmd.exe",
                '"beam working cmd"',
                "beam-catalogue-cmd",
                f'"{work / "beam working cmd.exe"}"',
            ]
            for attempt, executable in enumerate(executables):
                if attempt:
                    app["cmd"] = f"{executable} /d /c echo %BEAM_CATALOGUE_CHAIN%>main.txt"
                    fixture.api("apps", app)
                fixture.api("apps/launch", {"uuid": app_id})
                assert read_marker("prep.txt") == "base-one-$"
                assert read_marker("main.txt") == "base-one"
                assert read_marker("detached.txt") == "base-one"
                assert read_marker("wide.txt", "utf-16-le") == "Проверка среды"
                fixture.api("apps/close", {})
                assert read_marker("undo.txt") == "base-one"
                for marker in work.glob("*.txt"):
                    marker.unlink()
            print("PASS application commands resolve a fresh environment on every catalogue reload")

            malformed = {**app, "uuid": "f79082b2-bd90-4c28-9ee0-eeef13bbf09a",
                         "prep-cmd": [{"do": "cmd.exe /d /c echo $(unfinished"}]}
            write_catalogue([malformed, app])
            fixture.api("apps", malformed)
            assert fixture.web("/api/apps/launch", {"uuid": malformed["uuid"]})[0] == 400
            assert not list(work.glob("*.txt"))
            assert fixture.api("apps")["apps"] == [malformed, app]
            fixture.api("apps/launch", {"uuid": app_id})
            assert read_marker("main.txt") == "base-one"
            fixture.api("apps/close", {})
            for marker in work.glob("*.txt"):
                marker.unlink()
            fixture.api("apps/delete", {"uuid": malformed["uuid"]})
            fixture.api("apps/launch", {"uuid": app_id})
            assert read_marker("main.txt") == "base-one"
            fixture.api("apps/close", {})
            print("PASS malformed application stays editable while other applications can launch")
        finally:
            try:
                fixture.web("/api/apps/close", {})
            finally:
                fixture.stop(server)


if __name__ == "__main__":
    main()
