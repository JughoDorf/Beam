"""Verify the optional runtime before copying it into an offline installer."""
import argparse
import hashlib
import json
import re
import shutil
from pathlib import Path

SOURCE = Path(__file__).resolve().parent
RUNTIME_PINS = dict(re.findall(
    r'sha256\(module / "([^"]+)"\) == "([a-f0-9]{64})"',
    (SOURCE / 'runtime_windows.h').read_text(encoding='utf-8')))
FILES = {
    'beam-easytier-host.exe', 'easytier-core.exe', 'easytier-cli.exe',
    'wintun.dll', 'WinDivert64.sys', 'README.md', 'EASYTIER-TESTING.md',
    'licenses/Beam-GPL-3.0.txt', 'licenses/EasyTier-LGPL-3.0.txt',
    'licenses/Wintun-binary-license.txt', 'licenses/WinDivert-license.txt',
}


def digest(file):
    with file.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def verify_module(directory):
    directory = Path(directory)
    if directory.is_symlink() or not directory.is_dir():
        raise ValueError('Expected a runtime directory, not a link')
    actual = set()
    for file in directory.rglob('*'):
        name = file.relative_to(directory).as_posix()
        if file.is_symlink():
            raise ValueError('Runtime links are not allowed: ' + name)
        if file.is_file():
            actual.add(name)
        elif not file.is_dir() or name != 'licenses':
            raise ValueError('Unexpected runtime directory: ' + name)
    if actual != FILES | {'manifest.json'}:
        raise ValueError('Runtime files differ from the allowed payload')
    manifest = json.loads((directory / 'manifest.json').read_text(encoding='utf-8'))
    # 0.1.4: Beam ID support and bounded external-address observations; 0.1.6: stable data path.
    if manifest.get('module_version') not in {'0.1.4', '0.1.5', '0.1.6'} or manifest.get('easytier_version') != '2.6.4':
        raise ValueError('Unsupported runtime version')
    entries = manifest.get('files', [])
    if len(entries) != len(FILES) or {entry['name'] for entry in entries} != FILES:
        raise ValueError('Manifest must list each allowed file exactly once')
    if len(RUNTIME_PINS) != 4:
        raise ValueError('Missing runtime verification pins')
    for entry in entries:
        file = directory / entry['name']
        checksum = digest(file)
        if entry['bytes'] != file.stat().st_size or entry['sha256'] != checksum:
            raise ValueError('Manifest mismatch: ' + entry['name'])
        if entry['name'] in RUNTIME_PINS and checksum != RUNTIME_PINS[entry['name']]:
            raise ValueError('Unverified native runtime: ' + entry['name'])
    return manifest


def stage_module(source, destination):
    verify_module(source)
    destination = Path(destination)
    if destination.exists():
        raise ValueError('Use a fresh runtime staging directory')
    shutil.copytree(source, destination)
    verify_module(destination)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--destination', type=Path)
    args = parser.parse_args()
    if args.destination:
        stage_module(args.source, args.destination)
    else:
        verify_module(args.source)
    version = json.loads((args.source / 'manifest.json').read_text(encoding='utf-8'))['module_version']
    print(f'Verified Beam Connect {version}: 12 files; no profiles or keys')
