"""Copy built APKs using stable Beam names; signing remains a separate private step."""
from pathlib import Path
import hashlib
import json
import shutil
import re
import struct
import zipfile

ABIS = {'armeabi-v7a': (1, 40), 'arm64-v8a': (2, 183), 'x86': (1, 3), 'x86_64': (2, 62)}
NAMES = {'armeabi-v7a': 'arm32', 'arm64-v8a': 'arm64', 'x86': 'x86', 'x86_64': 'x86_64', 'universal': 'universal'}


def validate_native_payload(path, variant):
    """Gradle can succeed without the separately built Connect module. Fail closed."""
    expected = set(ABIS) if variant == 'universal' else {variant}
    with zipfile.ZipFile(path) as apk:
        names = apk.namelist()
        if len(names) != len(set(names)):
            raise ValueError(f'{path.name}: duplicate ZIP entries')
        actual = {name.split('/')[1] for name in names if name.startswith('lib/') and name.endswith('.so')}
        if actual != expected:
            raise ValueError(f'{path.name}: expected native ABIs {sorted(expected)}, got {sorted(actual)}')
        for abi in sorted(expected):
            for library in ('libmoonlight-core.so', 'libbeam_easytier.so'):
                name = f'lib/{abi}/{library}'
                if name not in names:
                    raise ValueError(f'{path.name}: missing {name}; prepare native libraries before packaging')
                with apk.open(name) as entry:
                    header = entry.read(20)
                elf_class, machine = ABIS[abi]
                if (len(header) != 20 or header[:4] != b'\x7fELF' or
                        header[4:7] != bytes((elf_class, 1, 1)) or
                        struct.unpack_from('<HH', header, 16) != (3, machine)):
                    raise ValueError(f'{path.name}: invalid ELF architecture for {name}')


def package(root):
    version = re.search(r'versionName\s+"(\d+\.\d+\.\d+)"', (root/'app/build.gradle').read_text(encoding='utf-8')).group(1)
    sources = [(abi, suffix, root/f'app/build/outputs/apk/release/app-{abi}-release-unsigned.apk')
               for abi, suffix in NAMES.items()]
    # Verify every variant before exporting any release artifact.
    for abi, _, source in sources:
        validate_native_payload(source, abi)
    output = root/'dist'
    output.mkdir(exist_ok=True)
    files = []
    for _, suffix, source in sources:
        target = output/f'BeamAndroid-{version}-{suffix}-unsigned.apk'
        shutil.copyfile(source, target)
        files.append({'name': target.name, 'bytes': target.stat().st_size, 'sha256': hashlib.sha256(target.read_bytes()).hexdigest()})
    (output/'build.json').write_text(json.dumps(files, indent=2)+'\n', encoding='utf-8')
    return files


if __name__ == '__main__':
    print(json.dumps(package(Path(__file__).resolve().parents[1])))
