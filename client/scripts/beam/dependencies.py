"""Install pinned Moonlight dependencies after verified download and safe extraction."""
from pathlib import Path, PurePosixPath
import argparse, hashlib, platform, shutil, stat, tempfile, urllib.request, uuid, warnings, zipfile

BASE = 'https://github.com/moonlight-stream/moonlight-qt-deps/releases/download/v17/'
ASSETS = {
    'windows': [('Windows-x64.zip', 47543206, '887ae9b8ed81a7c0d00c528c6ffca58afd76b9cfac82cd7abb56059d8151e68d'),
                ('Windows-ARM64.zip', 45942499, 'a905283b98450de9501f67b52a79ad35d785c0f9242b0de0a26fcfef93332e97')],
    'mac': [('macOS-universal.zip', 28841784, '2e206c3f29b7afcbc697d20ad8e5be242c05f087aad78aba49648e0e10f853a2')],
    'steamlink': [('steamlink.zip', 1480643, 'fc2f69fa7460617acd0ae3f7cd328b934667f5d72cf706d766adfa0d905c20fc')],
}

def linked(path):
    return path.is_symlink() or (path.exists() and bool(getattr(path.lstat(), 'st_file_attributes', 0) & 0x400))

def download(url, destination):
    request = urllib.request.Request(url, headers={'User-Agent':'Project-Beam-dependencies'})
    with urllib.request.urlopen(request, timeout=90) as response, Path(destination).open('wb') as output:
        count = 0
        while data := response.read(512 * 1024):
            count += len(data)
            if count > 128 * 1024 * 1024:
                raise ValueError('Dependency download is too large')
            output.write(data)

def extract(archive, destination):
    seen = set()
    with zipfile.ZipFile(archive) as bundle:
        total = 0
        for entry in bundle.infolist():
            name = entry.filename.replace('\\', '/')
            parts = PurePosixPath(name).parts
            if (not parts or name.startswith('/') or any(p in ('..', '.') for p in name.split('/')) or
                any(':' in p or p.endswith((' ', '.')) for p in parts)):
                raise ValueError('Unsafe dependency archive path')
            key = name.rstrip('/').casefold()
            if key in seen or stat.S_ISLNK(entry.external_attr >> 16):
                raise ValueError('Duplicate or linked dependency archive entry')
            seen.add(key)
            total += entry.file_size
            if total > 1024 * 1024 * 1024:
                raise ValueError('Dependency archive is too large')
            target = destination.joinpath(*parts)
            if not target.resolve().is_relative_to(destination.resolve()):
                raise ValueError('Dependency archive leaves staging directory')
            if entry.is_dir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                with bundle.open(entry) as source, target.open('wb') as output:
                    shutil.copyfileobj(source, output)

def install(target, assets, fetch=download):
    target = Path(target).absolute()
    if target.name not in ASSETS or linked(target) or linked(target.parent):
        raise ValueError('Expected an unlinked platform dependency directory')
    parent = target.parent.resolve()
    parent.mkdir(parents=True, exist_ok=True)
    target = parent / target.name
    # No old file is changed until every archive has passed verification.
    with tempfile.TemporaryDirectory(prefix='.beam-deps-', dir=parent) as temporary:
        staging = Path(temporary).resolve()
        assert staging.parent == parent
        payload = staging / 'payload'
        payload.mkdir()
        for name, size, digest in assets:
            if Path(name).name != name or '/' in name or '\\' in name:
                raise ValueError('Invalid dependency asset name')
            archive = staging / name
            fetch(BASE + name, archive)
            if archive.stat().st_size != size or hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
                raise ValueError('Dependency size/SHA-256 mismatch: ' + name)
            extract(archive, payload)
        if not any(payload.iterdir()):
            raise ValueError('Empty dependency payload')
        # The backup is outside the automatically cleaned staging directory:
        # even a failed rollback cannot delete the developer's previous libraries.
        previous = parent / ('.beam-deps-backup-' + uuid.uuid4().hex)
        assert previous.resolve().parent == parent and not previous.exists()
        moved = False
        try:
            if target.exists():
                target.rename(previous)
                moved = True
            payload.rename(target)
        except BaseException:
            if moved and not target.exists():
                try:
                    previous.rename(target)
                except OSError as error:
                    raise RuntimeError('Previous libraries retained at: ' + str(previous)) from error
            raise
        if moved:
            assert previous.resolve().parent == parent and not linked(previous)
            try:
                shutil.rmtree(previous)
            except OSError:
                warnings.warn('Dependencies installed; old backup retained at: ' + str(previous))

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--platform', choices=ASSETS, default={'Windows':'windows','Darwin':'mac','Linux':'steamlink'}.get(platform.system()))
    args = parser.parse_args()
    if args.platform is None:
        parser.error('Unsupported platform')
    target = Path(__file__).resolve().parents[2] / 'libs' / args.platform
    install(target, ASSETS[args.platform])
    print('Verified v17 dependencies installed:', target)

if __name__ == '__main__':
    main()
