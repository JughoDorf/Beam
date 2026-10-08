"""Build the pinned, minimal JNI tunnel for one Android ABI (API 24, 16 KB pages).

The main Beam client still supports API 21. EasyTier's getifaddrs dependency
requires API 24; the optional native library is never loaded on older devices.
"""
import argparse, hashlib, os, shutil, struct, subprocess, tarfile, urllib.request
from pathlib import Path

root = Path(__file__).resolve().parents[2]
p = argparse.ArgumentParser()
p.add_argument('--abi', required=True, choices=['armeabi-v7a', 'arm64-v8a', 'x86', 'x86_64'])
p.add_argument('--ndk', required=True, type=Path)
p.add_argument('--work', required=True, type=Path)
p.add_argument('--archive', type=Path)
p.add_argument('--output', type=Path)
args = p.parse_args()
args.work.mkdir(parents=True, exist_ok=True)
archive = args.archive or args.work/'EasyTier-v2.6.4.tar.gz'
if not archive.exists():
    with urllib.request.urlopen('https://codeload.github.com/EasyTier/EasyTier/tar.gz/refs/tags/v2.6.4', timeout=90) as response:
        data = response.read(32 * 1024 * 1024)
    archive.write_bytes(data)
assert hashlib.sha256(archive.read_bytes()).hexdigest() == '352c0866da709415a837405a6ce4f51b8dfae27e5d5c1da1fb4d8f7338e46795', 'Upstream source changed'
source = args.work/'EasyTier-2.6.4'
assert not source.exists(), 'Use a fresh per-ABI working directory'
with tarfile.open(archive) as tar:
    tar.extractall(args.work, filter='data')
subprocess.run(['python3', str(root/'common/easytier/android-native/prepare.py'), str(source)], check=True)
targets = {'armeabi-v7a': ('armv7-linux-androideabi', 'armv7a-linux-androideabi'),
           'arm64-v8a': ('aarch64-linux-android', 'aarch64-linux-android'),
           'x86': ('i686-linux-android', 'i686-linux-android'), 'x86_64': ('x86_64-linux-android', 'x86_64-linux-android')}
target, compiler = targets[args.abi]
toolchain = args.ndk/'toolchains/llvm/prebuilt/linux-x86_64/bin'
clang = toolchain/(compiler+'24-clang')
assert clang.is_file(), clang
env = dict(os.environ)
env['CARGO_TARGET_'+target.upper().replace('-', '_')+'_LINKER'] = str(clang)
env['CC_'+target.replace('-', '_')] = str(clang)
env['AR_'+target.replace('-', '_')] = str(toolchain/'llvm-ar')
env['CARGO_BUILD_JOBS'] = '2'
env['RUSTFLAGS'] = '-C link-arg=-Wl,-z,max-page-size=16384'
subprocess.run(['cargo', '+1.95.0', 'build', '--locked', '--release', '-p', 'beam-easytier-jni', '--target', target], cwd=source, env=env, check=True)
library = source/'target'/target/'release/libbeam_easytier.so'
data = library.read_bytes()
assert data[:4] == b'\x7fELF' and data[5] == 1, 'Expected a little-endian ELF library'
bits64 = data[4] == 2
phoff = struct.unpack_from('<Q' if bits64 else '<I', data, 32 if bits64 else 28)[0]
entry_size, count = struct.unpack_from('<HH', data, 54 if bits64 else 42)
alignments = []
for index in range(count):
    offset = phoff + index * entry_size
    if struct.unpack_from('<I', data, offset)[0] == 1:  # PT_LOAD
        alignments.append(struct.unpack_from('<Q' if bits64 else '<I', data, offset + (48 if bits64 else 28))[0])
assert alignments and min(alignments) >= 16384, 'Native tunnel must support Android 16 KB pages'
output = args.output or root/'android/app/src/main/jniLibs'/args.abi
output.mkdir(parents=True, exist_ok=True)
shutil.copyfile(library, output/library.name)
subprocess.run([str(toolchain/'llvm-readelf'), '-l', str(library)], check=True)
print(f'JNI {args.abi}: {library.stat().st_size} bytes, sha256 {hashlib.sha256(library.read_bytes()).hexdigest()}')
