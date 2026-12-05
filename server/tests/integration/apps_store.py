"""Exercise the Windows web app catalogue on a disposable Beam server."""

from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import uuid

import moonlight_accounts as fixture


def main():
    assert fixture.ROOT.is_relative_to(Path("C:/Temp"))
    assert fixture.ROOT.name.startswith("beam2-")
    assert fixture.SERVER.is_file()
    path = fixture.CONF / "apps.json"
    existing_id = "12f09ea8-f7ab-4592-9b01-fbb37fc6c432"
    legacy = {
        "env": {"BEAM_FIXTURE_NAME": "Сохранённое значение"},
        "extension": {"kept": True},
        "apps": [
            {"name": "Экран", "elevated": ["YES"], "exit-timeout": " +7 seconds",
             "prep-cmd": [{"do": "", "undo": "", "elevated": "true"}],
             "launching": True},
            {"name": "Television", "uuid": existing_id, "auto-detach": "OFF",
             "scale-factor": "100", "extension": [1, 2]},
        ],
    }
    path.write_text(json.dumps(legacy, ensure_ascii=False), encoding="utf-8-sig")

    def file_state():
        return json.loads(path.read_text(encoding="utf-8"))

    def names():
        return [app["name"] for app in fixture.api("apps")["apps"]]

    before_migration = path.read_bytes()
    server_log = fixture.ROOT / "moonlight-server.log"
    log_offset = server_log.stat().st_size if server_log.exists() else 0
    with fixture.deny_state_replacement(path):
        server = fixture.start()
        try:
            assert names() == ["Экран", "Television"]
            assert path.read_bytes() == before_migration
            assert b"Could not save migrated applications" in server_log.read_bytes()[log_offset:]
        finally:
            fixture.stop(server)
    print("PASS server starts with a valid legacy catalogue while migration cannot save it")

    server = fixture.start()
    try:
        migrated = file_state()
        desktop, tv = migrated["apps"]
        assert uuid.UUID(desktop["uuid"]).version == 4
        assert desktop["elevated"] is True and desktop["exit-timeout"] == 7
        assert desktop["prep-cmd"][0]["elevated"] is True and "launching" not in desktop
        assert tv == {**legacy["apps"][1], "auto-detach": False, "scale-factor": 100}
        assert migrated["version"] == 2 and migrated["env"] == legacy["env"]
        contents = fixture.api("apps")
        assert {key: contents[key] for key in migrated} == migrated
        assert contents["host_uuid"] and "current_app" in contents
        print("PASS migrated v1, preserved identifiers and extension fields, served the live catalogue")

        before = path.read_bytes()
        assert fixture.web("/api/apps", {"name": "Unauthenticated"}, auth=False)[0] != 200
        with fixture.deny_state_replacement(path):
            code, _, body = fixture.web("/api/apps", {"name": "Blocked write"})
            assert code == 400 and not json.loads(body)["status"], (code, body)
            assert path.read_bytes() == before and not list(path.parent.glob(".beam-state-*.tmp"))
            assert names() == ["Экран", "Television"]
        for route, data in (("apps", {"uuid": 5}), ("apps/reorder", {"order": 5}),
                            ("apps/delete", {"uuid": 5})):
            assert fixture.web(f"/api/{route}", data)[0] == 400
            assert path.read_bytes() == before
        print("PASS write failure reports a web error, leaves the catalogue intact and removes temporary data")

        fixture.api("apps", {"name": "TV", "uuid": existing_id, "launching": True, "index": 5,
                             "prep-cmd": [], "detached": []})
        assert file_state()["apps"][1] == {"name": "TV", "uuid": existing_id}
        with ThreadPoolExecutor(max_workers=8) as pool:
            list(pool.map(lambda index: fixture.api("apps", {"name": f"App {index}"}), range(8)))
        concurrent = file_state()
        assert set(names()) == {"Экран", "TV", *(f"App {index}" for index in range(8))}
        ids = {app["uuid"] for app in concurrent["apps"]}
        assert len(ids) == 10
        first = concurrent["apps"][-1]
        fixture.api("apps/reorder", {"order": [first["uuid"], existing_id, "unknown", 5, first["uuid"]]})
        assert file_state()["apps"] == [first, concurrent["apps"][1], concurrent["apps"][0],
                                       *concurrent["apps"][2:-1]]
        fixture.api("apps/delete", {"uuid": first["uuid"]})
        fixture.api("apps/delete", {"uuid": first["uuid"]})
        saved = file_state()
        assert saved["extension"] == legacy["extension"]
        assert saved["env"] == legacy["env"] and first["name"] not in names()
        print("PASS update, concurrent inserts, partial reorder, and repeated delete")
    finally:
        fixture.stop(server)

    server = fixture.start()
    try:
        assert file_state() == saved and names() == [app["name"] for app in saved["apps"]]
        print("PASS restored the same catalogue after a server restart")
    finally:
        fixture.stop(server)


if __name__ == "__main__":
    main()
