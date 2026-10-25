"""No downloads or real dependencies: acquisition failure preserves old files."""
from pathlib import Path
import hashlib, importlib.util, os, shutil, subprocess, tempfile, unittest, zipfile
from unittest.mock import patch

source = Path(__file__).resolve().parents[2] / 'scripts/beam/dependencies.py'
spec = importlib.util.spec_from_file_location('dependencies', source)
deps = importlib.util.module_from_spec(spec)
spec.loader.exec_module(deps)

class Dependencies(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.target = self.root / 'libs/windows'
        self.target.mkdir(parents=True)
        (self.target / 'keep.lib').write_bytes(b'previous')
    def asset(self, name='fixture.zip', files=None):
        path = self.root / name
        with zipfile.ZipFile(path, 'w') as bundle:
            for key,value in (files or {'lib/x64/new.lib':b'verified'}).items():bundle.writestr(key,value)
        return (name,path.stat().st_size,hashlib.sha256(path.read_bytes()).hexdigest())
    def fetch(self,url,destination):shutil.copyfile(self.root/url.rsplit('/',1)[1],destination)
    def preserved(self):
        self.assertEqual((self.target/'keep.lib').read_bytes(),b'previous')
        self.assertFalse(list(self.target.parent.glob('.beam-deps-*')))
    def test_verified_replacement(self):
        deps.install(self.target,[self.asset()],self.fetch)
        self.assertEqual((self.target/'lib/x64/new.lib').read_bytes(),b'verified')
        self.assertFalse((self.target/'keep.lib').exists())
    def test_download_failure(self):
        def fail(*args):raise OSError('offline')
        with self.assertRaises(OSError):deps.install(self.target,[self.asset()],fail)
        self.preserved()
    def test_digest_mismatch(self):
        name,size,_=self.asset()
        with self.assertRaises(ValueError):deps.install(self.target,[(name,size,'0'*64)],self.fetch)
        self.preserved()
    def test_second_archive_failure(self):
        first=self.asset();second=self.asset('other.zip')
        with self.assertRaises(ValueError):deps.install(self.target,[first,(second[0],0,second[2])],self.fetch)
        self.preserved()
    def test_unsafe_paths(self):
        for name in ('../escape','/escape','C:/escape','a/../../escape','a\\..\\escape','a/./escape','a /escape'):
            with self.subTest(name=name):
                with self.assertRaises(ValueError):deps.install(self.target,[self.asset(files={name:b'bad'})],self.fetch)
                self.preserved()
    def test_case_alias(self):
        with self.assertRaises(ValueError):deps.install(self.target,[self.asset(files={'a.lib':b'a','A.lib':b'b'})],self.fetch)
        self.preserved()
    def test_corrupt_archive(self):
        path=self.root/'corrupt.zip';path.write_bytes(b'invalid zip')
        asset=(path.name,path.stat().st_size,hashlib.sha256(path.read_bytes()).hexdigest())
        with self.assertRaises(zipfile.BadZipFile):deps.install(self.target,[asset],self.fetch)
        self.preserved()
    def test_linked_target(self):
        alias=self.root/'windows'
        try:alias.symlink_to(self.target,target_is_directory=True)
        except OSError:
            if os.name!='nt':raise
            assert alias.resolve().is_relative_to(self.root.resolve()) and self.target.resolve().is_relative_to(self.root.resolve())
            subprocess.run(['cmd.exe','/d','/c','mklink','/J',str(alias),str(self.target)],check=True,capture_output=True)
        with self.assertRaises(ValueError):deps.install(alias,[self.asset()],self.fetch)
        self.preserved()
    def test_commit_failure_rolls_back(self):
        rename=Path.rename
        def fail(path,target):
            if path.name=='payload':raise OSError('locked target')
            return rename(path,target)
        with patch.object(Path,'rename',fail),self.assertRaises(OSError):deps.install(self.target,[self.asset()],self.fetch)
        self.preserved()
    def test_rollback_failure_retains_backup(self):
        rename=Path.rename
        def fail(path,target):
            if path.name=='payload' or path.name.startswith('.beam-deps-backup-'):raise OSError('locked')
            return rename(path,target)
        with patch.object(Path,'rename',fail),self.assertRaises(RuntimeError):deps.install(self.target,[self.asset()],self.fetch)
        backups=list(self.target.parent.glob('.beam-deps-backup-*'))
        self.assertEqual(len(backups),1)
        self.assertEqual((backups[0]/'keep.lib').read_bytes(),b'previous')

if __name__ == '__main__':unittest.main()
