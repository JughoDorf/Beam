"""Check the BeamSetup switches of the server installer without installing anything.

  python setup_options.py <makensis.exe> <work folder>

Builds setup_options.nsi (user rights, no install, quits in .onInit) and runs it with the switch
combinations BeamSetup passes, then checks the selected components and the admin password
hand-over: the password file must be read (including a quoted path with spaces and Cyrillic
letters) and deleted, and short passwords must be ignored.
"""
import subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
makensis, work = Path(sys.argv[1]), Path(sys.argv[2])
work.mkdir(parents=True, exist_ok=True)
exe = work / 'setup-options-test.exe'
subprocess.run([str(makensis), '-V2', '-INPUTCHARSET', 'UTF8', f'-DOUTFILE={exe}', str(HERE / 'setup_options.nsi')], check=True)


def run(*switches):
    result = work / 'result.txt'
    result.unlink(missing_ok=True)
    # A raw command line, exactly as BeamSetup's ExecWait builds it (no extra escaping of quotes).
    command = ' '.join([f'"{exe}"', *switches, f'/RESULT="{result}"'])
    code = subprocess.run(command, timeout=30).returncode
    assert code == 0, code
    return dict(line.split('=', 1) for line in result.read_text(encoding='utf-8').split())


def password_file(text, folder):
    folder.mkdir(parents=True, exist_ok=True)
    path = folder / 'beam-admin-setup.txt'
    path.write_bytes(b'\xff\xfe' + text.encode('utf-16-le'))
    return path


failures = []
def check(ok, what):
    print(('PASS ' if ok else 'FAIL ') + what)
    if not ok:
        failures.append(what)


plain = run()
check(plain == dict(autostart='1', gamepad='1', virtual='1', easytier='0', password_length='0', password_matches='0'),
      'no switches: the separate installer keeps its defaults')
check(run('/NOAUTOSTART', '/NOGAMEPAD', '/NOVIRTUAL') == dict(autostart='0', gamepad='0', virtual='0', easytier='0',
                                                             password_length='0', password_matches='0'),
      'options can be left out')
check(run('/EASYTIER')['easytier'] == '1' and run('/NOEASYTIER')['easytier'] == '0', 'EasyTier on and off')
check(run('/NOEASYTIER', '/NOGAMEPAD')['gamepad'] == '0', '/NOEASYTIER is not mistaken for /EASYTIER')
secret = 'Пароль 42 ✓'
spaced = password_file(secret, work / 'Временная папка с пробелами')
got = run(f'/ADMINPASSWORDFILE="{spaced}"', '/EASYTIER')
check(got['password_matches'] == '1' and got['password_length'] == str(len(secret)) and got['easytier'] == '1',
      'password read from a quoted path with spaces and Cyrillic letters')
check(not spaced.exists(), 'password file deleted after reading')
short = password_file('abc', work / 'short')
check(run(f'/ADMINPASSWORDFILE={short}')['password_length'] == '0' and not short.exists(),
      'too short password ignored, file still deleted')
check(run('/ADMINPASSWORDFILE=' + str(work / 'missing.txt'))['password_length'] == '0', 'missing file ignored')
print('SETUP OPTIONS', 'PASS' if not failures else 'FAIL')
sys.exit(1 if failures else 0)
