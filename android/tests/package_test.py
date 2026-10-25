"""Release regression: an otherwise valid Gradle APK must include Beam Connect."""
import importlib.util
from pathlib import Path
import struct
import tempfile
import unittest
import zipfile

spec = importlib.util.spec_from_file_location('beam_package', Path(__file__).resolve().parents[1]/'scripts/package.py')
package = importlib.util.module_from_spec(spec)
spec.loader.exec_module(package)


class ReleasePayload(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def apk(self, name='app.apk', abis=('arm64-v8a',), omit='', corrupt=''):
        path = self.root/name
        with zipfile.ZipFile(path, 'w') as apk:
            apk.writestr('classes.dex', b'fixture')
            for abi in abis:
                for lib in ('libmoonlight-core.so', 'libbeam_easytier.so'):
                    if lib == omit:
                        continue
                    cls, machine = package.ABIS[abi]
                    data = bytearray(64)
                    data[:7] = b'\x7fELF'+bytes((cls, 1, 1))
                    struct.pack_into('<HH', data, 16, 3, machine)
                    apk.writestr(f'lib/{abi}/{lib}', b'broken' if lib == corrupt else data)
        return path

    def test_complete_split_and_universal(self):
        for abi in package.ABIS:
            package.validate_native_payload(self.apk(abis=(abi,)), abi)
        package.validate_native_payload(self.apk(abis=tuple(package.ABIS)), 'universal')

    def test_gradle_success_without_connect_is_not_release(self):
        with self.assertRaisesRegex(ValueError, 'missing.*libbeam_easytier'):
            package.validate_native_payload(self.apk(omit='libbeam_easytier.so'), 'arm64-v8a')

    def test_missing_core(self):
        with self.assertRaisesRegex(ValueError, 'missing.*libmoonlight-core'):
            package.validate_native_payload(self.apk(omit='libmoonlight-core.so'), 'arm64-v8a')

    def test_wrong_split_and_incomplete_universal(self):
        for variant in ('armeabi-v7a', 'universal'):
            with self.assertRaisesRegex(ValueError, 'expected native ABIs'):
                package.validate_native_payload(self.apk(), variant)

    def test_bad_native_file(self):
        with self.assertRaisesRegex(ValueError, 'invalid ELF'):
            package.validate_native_payload(self.apk(corrupt='libbeam_easytier.so'), 'arm64-v8a')

    def test_no_partial_export_if_last_variant_incomplete(self):
        (self.root/'app').mkdir()
        (self.root/'app/build.gradle').write_text('versionName "2.3.0"')
        folder = self.root/'app/build/outputs/apk/release'
        folder.mkdir(parents=True)
        for abi in package.NAMES:
            path = self.apk(name=f'app-{abi}-release-unsigned.apk',
                            abis=tuple(package.ABIS) if abi == 'universal' else (abi,),
                            omit='libbeam_easytier.so' if abi == 'universal' else '')
            path.rename(folder/path.name)
        with self.assertRaisesRegex(ValueError, 'missing'):
            package.package(self.root)
        self.assertFalse((self.root/'dist').exists())


if __name__ == '__main__':
    unittest.main()
