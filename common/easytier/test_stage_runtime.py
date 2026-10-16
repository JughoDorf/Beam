"""Exercise installer staging with damaged, extra and unpinned payloads."""
import hashlib
import importlib.util
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

spec = importlib.util.spec_from_file_location('stage_runtime', Path(__file__).with_name('stage-runtime.py'))
runtime = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runtime)


class RuntimeStagingTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.source = Path(self.temp.name) / 'module'
        self.source.mkdir()
        entries = []
        for name in sorted(runtime.FILES):
            file = self.source / name
            file.parent.mkdir(exist_ok=True)
            file.write_bytes(('fixture:' + name).encode())
            entries.append({'name': name, 'bytes': file.stat().st_size, 'sha256': runtime.digest(file)})
        self.manifest = {'module_version': '0.1.4', 'easytier_version': '2.6.4', 'files': entries}
        self.write_manifest()
        pins = {name: runtime.digest(self.source / name) for name in runtime.RUNTIME_PINS}
        self.patch = patch.dict(runtime.RUNTIME_PINS, pins, clear=True)
        self.patch.start()
        self.addCleanup(self.patch.stop)

    def write_manifest(self):
        (self.source / 'manifest.json').write_text(json.dumps(self.manifest), encoding='utf-8')

    def test_connect_and_legacy_versions_are_both_accepted(self):
        for version in ['0.1.4', '0.1.5', '0.1.6']:
            self.manifest['module_version'] = version
            self.write_manifest()
            runtime.verify_module(self.source)

    def test_verified_copy_preserves_all_files(self):
        destination = self.source.parent / 'stage'
        runtime.stage_module(self.source, destination)
        for name in runtime.FILES | {'manifest.json'}:
            self.assertEqual((self.source / name).read_bytes(), (destination / name).read_bytes())

    def test_changed_binary_rejected_before_destination_created(self):
        (self.source / 'easytier-core.exe').write_bytes(b'damaged')
        destination = self.source.parent / 'stage'
        with self.assertRaises(ValueError):
            runtime.stage_module(self.source, destination)
        self.assertFalse(destination.exists())

    def test_self_consistent_manifest_cannot_override_native_pin(self):
        (self.source / 'easytier-core.exe').write_bytes(b'replacement')
        for entry in self.manifest['files']:
            if entry['name'] == 'easytier-core.exe':
                entry.update(bytes=11, sha256=hashlib.sha256(b'replacement').hexdigest())
        self.write_manifest()
        with self.assertRaisesRegex(ValueError, 'Unverified native runtime'):
            runtime.verify_module(self.source)

    def test_private_profile_and_unknown_dll_rejected(self):
        for name in ['core.toml', 'Packet.dll']:
            with self.subTest(name=name):
                file = self.source / name
                file.write_text('must not ship')
                with self.assertRaises(ValueError):
                    runtime.verify_module(self.source)
                file.unlink()

    def test_manifest_traversal_and_duplicates_rejected(self):
        original = self.manifest['files'][0].copy()
        for name in ['../private.key', self.manifest['files'][1]['name']]:
            with self.subTest(name=name):
                self.manifest['files'][0]['name'] = name
                self.write_manifest()
                with self.assertRaises(ValueError):
                    runtime.verify_module(self.source)
        self.manifest['files'][0] = original

    def test_missing_license_rejected(self):
        (self.source / 'licenses/Beam-GPL-3.0.txt').unlink()
        with self.assertRaises(ValueError):
            runtime.verify_module(self.source)

    def test_existing_destination_not_overwritten(self):
        destination = self.source.parent / 'stage'
        destination.mkdir()
        sentinel = destination / 'saved.key'
        sentinel.write_text('keep')
        with self.assertRaises(ValueError):
            runtime.stage_module(self.source, destination)
        self.assertEqual(sentinel.read_text(), 'keep')


if __name__ == '__main__':
    unittest.main()
