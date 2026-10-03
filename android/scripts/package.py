"""Copy built APKs using stable Beam names; signing remains a separate private step."""
from pathlib import Path
import hashlib
import json
import shutil

root = Path(__file__).resolve().parents[1]
output = root/'dist'
output.mkdir(exist_ok=True)
names = {'armeabi-v7a': 'arm32', 'arm64-v8a': 'arm64', 'x86': 'x86', 'x86_64': 'x86_64', 'universal': 'universal'}
files = []
for abi, suffix in names.items():
    source = root/f'app/build/outputs/apk/release/app-{abi}-release-unsigned.apk'
    assert source.is_file(), source
    target = output/f'BeamAndroid-0.1.0-{suffix}-unsigned.apk'
    shutil.copyfile(source, target)
    files.append({'name': target.name, 'bytes': target.stat().st_size, 'sha256': hashlib.sha256(target.read_bytes()).hexdigest()})
(output/'build.json').write_text(json.dumps(files, indent=2)+'\n', encoding='utf-8')
print(json.dumps(files))
