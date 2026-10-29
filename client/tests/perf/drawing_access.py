"""Native API/store regression on a disposable fixture, never an installed Beam.

python drawing_access.py --root C:/Temp/beam2-lan235 --variant livec
No stream, drawing overlay, input or display change is started. Fixture credentials
stay local; the complete original account file is restored after stopping the host.
"""
import argparse
import json
import secrets
from pathlib import Path
import run_scenarios as rs


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--variant', required=True)
    args = parser.parse_args()
    fixture = rs.Fixture(args.root, args.variant)
    rs.WEB, rs.DEVICE = 'https://127.0.0.1:48001', 'https://127.0.0.1:47995'
    store = fixture.server_exe.parent / 'config/beam_users.json'
    original = store.read_bytes()
    legacy = json.loads(original)
    names = {user['name'] for user in legacy['users']}
    assert names
    for user in legacy['users']:
        # An obsolete style value must neither configure expiry nor discard the account.
        user['drawing_seconds'] = 'obsolete-client-setting'
    try:
        store.write_text(json.dumps(legacy), encoding='utf-8')
        fixture.start_server('drawing-access-only')

        def users():
            status, _, raw = fixture.web('/api/beam/users')
            assert status == 200
            reply = json.loads(raw)
            assert reply['status'] and names <= {user['name'] for user in reply['users']}
            assert all('drawing_seconds' not in user for user in reply['users'])
            return reply['users']

        users()
        name = 'drawing-access-test'
        assert name not in names
        for index, obsolete in enumerate([60, 0, 'ignored', {'ignored': True}]):
            body = dict(name=name, old_name=name if index else '', password='' if index else secrets.token_hex(16),
                        control=False, gamepad=False, drawing=True, displays=[], enabled=True, silent=True,
                        drawing_seconds=obsolete)
            status, _, raw = fixture.web('/api/beam/users', body, 'POST')
            assert status == 200 and json.loads(raw)['status']
            user = next(user for user in users() if user['name'] == name)
            assert user['drawing'] and not user['control'] and not user['gamepad'] and user['silent']
            persisted = json.loads(store.read_text(encoding='utf-8'))
            assert all('drawing_seconds' not in user for user in persisted['users'])
        print('PASS: native user API/store: legacy accounts survive, expiry is not configurable or stored, drawing grants no keyboard/mouse/gamepad')
    finally:
        fixture.stop_all()
        store.write_bytes(original)


if __name__ == '__main__':
    main()
