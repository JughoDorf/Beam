"""Run the real optional NSIS section in isolation, with firewall calls recorded."""
import argparse
import configparser
import os
import subprocess
import tempfile
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--makensis', required=True)
args = parser.parse_args()
if os.name != 'nt':
    raise SystemExit('This integration test executes NSIS and requires Windows')
with tempfile.TemporaryDirectory(prefix='beam-nsis-') as temporary:
    root = Path(temporary)
    stage = root / 'stage/easytier'
    stage.mkdir(parents=True)
    payload = {'beam-easytier-host.exe': b'new helper', 'easytier-core.exe': b'new core',
               'easytier-cli.exe': b'new CLI', 'wintun.dll': b'driver library', 'WinDivert64.sys': b'optional driver',
               'manifest.json': b'{"module_version":"0.1.4"}', 'licenses/Beam-GPL-3.0.txt': b'fixture license'}
    for name, data in payload.items():
        file = stage / name
        file.parent.mkdir(exist_ok=True)
        file.write_bytes(data)
    installer = root / 'test.exe'
    subprocess.run([args.makensis, '-V2', '-INPUTCHARSET', 'UTF8', '-DSTAGE=' + str(stage.parent),
                    '-DTEST_DIRECTORY=' + str(root/'default'), '-DOUTFILE=' + str(installer), str(Path(__file__).with_suffix('.nsi'))], check=True)
    for case in ['fresh', 'selected', 'without-server', 'update', 'update-declined']:
        target = root / case
        config = target / 'Server/config/easytier/profile'
        config.parent.mkdir(parents=True)
        config.write_bytes(b'keep private configuration')
        module = target / 'Server/easytier'
        existing = case.startswith('update')
        if existing:
            module.mkdir()
            (module / 'beam-easytier-host.exe').write_bytes(b'old helper')
        subprocess.run([str(installer), '/S', '/CASE=' + case, '/D=' + str(target)], check=True, timeout=30)
        report = configparser.ConfigParser()
        report.read(target / 'report.ini', encoding='utf-16')
        selected = case in ['selected', 'update']
        assert report['selection']['easytier'] == str(int(selected)), case
        assert report.has_section('firewall') == selected, case
        assert config.read_bytes() == b'keep private configuration', case
        assert not (target / 'Client').exists(), case
        if selected:
            module = target / 'Connect'
            for name, data in payload.items():
                assert (module / name).read_bytes() == data, case + ':' + name
            assert report['firewall']['component'] == 'Server', case
            assert Path(report['firewall']['program']) == module / 'easytier-core.exe', case
        elif existing:
            assert (module / 'beam-easytier-host.exe').read_bytes() == b'old helper', case
            assert not (module / 'easytier-core.exe').exists(), case
        else:
            assert not module.exists(), case
        print('PASS:', case, '(config retained, no client or system changes)')
