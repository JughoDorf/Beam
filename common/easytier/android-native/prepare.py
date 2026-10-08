"""Add the small Beam JNI crate to a verified EasyTier 2.6.4 source tree."""
from pathlib import Path
import argparse, shutil, subprocess

p = argparse.ArgumentParser()
p.add_argument('source', type=Path)
args = p.parse_args()
here = Path(__file__).resolve().parent
source = args.source.resolve()
assert 'version = "2.6.4"' in (source/'easytier/Cargo.toml').read_text()
subprocess.run(['git', 'apply', '--check', str(here.parent/'beam-android-sockets.patch')], cwd=source, check=True)
subprocess.run(['git', 'apply', str(here.parent/'beam-android-sockets.patch')], cwd=source, check=True)
destination = source/'easytier-contrib/beam-android-jni'
assert not destination.exists(), 'Use a fresh source tree'
shutil.copytree(here, destination, ignore=shutil.ignore_patterns('__pycache__', 'prepare.py', 'EasyTier-Cargo.lock'))
shutil.copyfile(here/'EasyTier-Cargo.lock', source/'Cargo.lock')
workspace = source/'Cargo.toml'
text = workspace.read_text()
text = text.replace('members = [', 'members = [\n    "easytier-contrib/beam-android-jni",', 1)
workspace.write_text(text)
