"""Exercise the production shared-payload macros in a disposable, user-level fixture.

No real installer, UAC, registry, firewall, driver, service or network is used.
The fixture contains text files with EXE names, never executed as programs.
"""
import argparse
import configparser
import ctypes
import json
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--makensis', type=Path, required=True)
parser.add_argument('--work', type=Path, required=True)
args = parser.parse_args()
work = args.work.resolve()
assert work.is_relative_to(Path('C:/Temp')) and not work.exists()
work.mkdir()
payload = work / 'payload'
payload.mkdir()
names = ['beam-easytier-host.exe', 'easytier-core.exe', 'easytier-cli.exe', 'wintun.dll', 'WinDivert64.sys']
for name in names:
    (payload / name).write_bytes(('fixture: '+name).encode())
(payload / 'licenses').mkdir()
(payload / 'licenses/Beam-GPL-3.0.txt').write_bytes(b'fixture license')
(payload / 'manifest.json').write_bytes(b'{"module_version":"0.1.4","fixture":true}\n')
script = work / 'fixture.nsi'
exe = work / 'fixture.exe'
macros = Path(__file__).with_name('install-module.nsh').resolve()
script.write_text(r'''
Unicode true
RequestExecutionLevel user
SilentInstall silent
InstallDir "INSTALLATION"
OutFile "EXE"
!include "LogicLib.nsh"
!include "FileFunc.nsh"
Var Operation
!macro ConfigureBeamEasyTierFirewall Directory Component
  WriteINIStr "$INSTDIR\report.ini" "copy" "${Component}" "${Directory}"
!macroend
!include "MACROS"
Function .onInit
  ${GetParameters} $0
  ${GetOptions} $0 "/OP=" $Operation
FunctionEnd
Section
  ${If} $Operation == "server"
    !insertmacro InstallBeamEasyTier "PAYLOAD" "$INSTDIR\Server" Server
  ${ElseIf} $Operation == "client"
    !insertmacro InstallBeamEasyTier "PAYLOAD" "$INSTDIR\Client" Client
  ${ElseIf} $Operation == "external"
    !insertmacro CopyBeamConnectPayload "PAYLOAD" "$INSTDIR\Client" External
  ${ElseIf} $Operation == "remove-server"
    Delete "$INSTDIR\Server\beam-server.exe"
    !insertmacro RemoveUnusedBeamConnect
  ${ElseIf} $Operation == "remove-client"
    Delete "$INSTDIR\Client\Beam.exe"
    !insertmacro RemoveUnusedBeamConnect
  ${EndIf}
SectionEnd
'''.replace('INSTALLATION', str(work/'installation')).replace('EXE', str(exe)).replace('MACROS', str(macros)).replace('PAYLOAD', str(payload)), encoding='utf-8')
subprocess.run([str(args.makensis), '-V2', '-INPUTCHARSET', 'UTF8', str(script)], check=True)
target = work / 'installation'
for component, name in [('Server', 'beam-server.exe'), ('Client', 'Beam.exe')]:
    directory = target / component
    directory.mkdir(parents=True)
    (directory / name).write_bytes(b'fixture component')
    legacy = directory / 'easytier'
    legacy.mkdir()
    for binary in names:
        (legacy / binary).write_bytes(b'old fixture')
    (legacy / 'my-profile.toml').write_bytes(b'private fixture profile')
    (directory / 'config').mkdir()
    (directory / 'config/users.json').write_bytes(b'private fixture users')

def run(operation):
    subprocess.run([str(exe), '/S', '/OP='+operation, '/D='+str(target)], check=True, timeout=30)

def verify_payload():
    for source in payload.rglob('*'):
        if source.is_file():
            assert (target / 'Connect' / source.relative_to(payload)).read_bytes() == source.read_bytes()

run('server')
verify_payload()
(payload/'beam-easytier-host.exe').write_bytes(b'updated fixture helper')
(payload/'manifest.json').write_bytes(b'{"module_version":"0.1.5","fixture":true}\n')
subprocess.run([str(args.makensis), '-V2', '-INPUTCHARSET', 'UTF8', str(script)], check=True)
run('server')
verify_payload()
assert not (target/'Connect.previous').exists()
# A second component must reuse an identical payload, even while a native file is locked.
kernel = ctypes.WinDLL('kernel32', use_last_error=True)
kernel.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p,
                               ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
kernel.CreateFileW.restype = ctypes.c_void_p
kernel.CloseHandle.argtypes = [ctypes.c_void_p]
handle = kernel.CreateFileW(str(target/'Connect/easytier-core.exe'), 0x80000000, 0, None, 3, 0, None)
assert handle not in (None, ctypes.c_void_p(-1).value)
try:
    run('client')
    run('external')
finally:
    kernel.CloseHandle(handle)
verify_payload()
# An incomplete external source cannot replace a complete working runtime.
core_data = (payload/'easytier-core.exe').read_bytes()
(payload/'easytier-core.exe').unlink()
run('external')
assert (target/'Connect/easytier-core.exe').read_bytes() == core_data
(payload/'easytier-core.exe').write_bytes(core_data)
verify_payload()
report = configparser.ConfigParser()
report.read(target/'report.ini', encoding='utf-8-sig')
assert set(report['copy']) == {'server', 'client', 'external'}
for value in report['copy'].values():
    assert Path(value) == target / 'Connect'
for component in ['Server', 'Client']:
    assert (target/component/'easytier/my-profile.toml').read_bytes() == b'private fixture profile'
    assert (target/component/'config/users.json').read_bytes() == b'private fixture users'
    assert all(not (target/component/'easytier'/name).exists() for name in names)
run('remove-server')
verify_payload()
run('remove-client')
assert not (target/'Connect').exists()
assert (target/'Server/config/users.json').exists() and (target/'Client/config/users.json').exists()
result = {'passed': ['shared copy', 'complete runtime upgrade', 'incomplete payload refused', 'identical locked payload reused', 'external payload reused',
                     'legacy programs pruned', 'profiles preserved', 'first uninstall retains shared files',
                     'last uninstall removes shared files'], 'registry_firewall_service_network_changes': False}
(work/'result.json').write_text(json.dumps(result, indent=2)+'\n', encoding='utf-8')
print('PASS:', ', '.join(result['passed']))
