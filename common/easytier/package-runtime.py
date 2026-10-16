"""Package verified binaries only; no Npcap, private profiles or extra services."""
import argparse, hashlib, json, re, shutil, subprocess, zipfile
from pathlib import Path
parser=argparse.ArgumentParser()
for name in ['upstream-zip','wintun-sdk','native-binaries','host','output','windivert-license','easytier-license']:
    parser.add_argument('--'+name,type=Path,required=True)
parser.add_argument('--makensis',required=True)
args=parser.parse_args()
source=Path(__file__).resolve().parent;repo=source.parents[1]
def digest(data):return hashlib.sha256(data).hexdigest()
assert digest(args.upstream_zip.read_bytes())=='27af91e270e554709b048bd32327fefd2dfce5062ae1e8701af7550c6f525f84'
assert digest(args.wintun_sdk.read_bytes())=='07c256185d6ee3652e09fa55c0b673e2624b565e02c4b9091c79ca7d2f24ef51'
stage=args.output.resolve()/'module-stage';module=stage/'easytier'
assert not stage.exists(), 'Use a fresh staging directory'
module.mkdir(parents=True)
pins=dict(re.findall(r'sha256\(module / "([^"]+)"\) == "([a-f0-9]{64})"', (source/'runtime_windows.h').read_text()))
with zipfile.ZipFile(args.upstream_zip) as upstream,zipfile.ZipFile(args.wintun_sdk) as sdk:
    for name in ['easytier-core.exe','easytier-cli.exe']:
        data=(args.native_binaries/name).read_bytes()
        assert digest(data)==pins[name], 'Update runtime hashes before packaging'
        (module/name).write_bytes(data)
    for name in ['wintun.dll','WinDivert64.sys']:
        data=upstream.read('easytier-windows-x86_64/'+name)
        assert digest(data)==pins[name]
        (module/name).write_bytes(data)
    licenses=module/'licenses';licenses.mkdir()
    (licenses/'Wintun-binary-license.txt').write_bytes(sdk.read('wintun/LICENSE.txt'))
shutil.copyfile(args.host,module/'beam-easytier-host.exe')
shutil.copyfile(repo/'server/LICENSE',licenses/'Beam-GPL-3.0.txt')
shutil.copyfile(args.easytier_license,licenses/'EasyTier-LGPL-3.0.txt')
shutil.copyfile(args.windivert_license,licenses/'WinDivert-license.txt')
shutil.copyfile(repo/'docs/EASYTIER.md',module/'README.md')
# The setup guide is named README.md inside the optional runtime package.
testing=(repo/'docs/EASYTIER-TESTING.md').read_text(encoding='utf-8').replace('](EASYTIER.md)', '](README.md)')
(module/'EASYTIER-TESTING.md').write_text(testing,encoding='utf-8')
shutil.copyfile(repo/'server/beam.ico',stage/'beam.ico')
manifest={'module_version':'0.1.6','easytier_version':'2.6.4','upstream_commit':'8428a89d',
          'modifications':'Windows pnet adapter enumeration uses IP Helper; raw Ethernet capture unsupported. Local RPC is read-only and excludes private configuration. UDP receive buffers use a 512 KiB floor on Windows. No Beam streaming changes. Beam Connect integration 0.1.5 reads Beam ID profiles, adds inbound ACL filters constrained to the ID subnet, and queries status every 30 seconds when hidden. Only status CLI processes have below-normal priority. The helper observes native external addresses at most every 30 seconds; private configuration is excluded from RPC responses. Client and server share an installed Connect directory; legacy module paths and invitation tokens are compatible. Module 0.1.6 keeps one data path per peer: UDP tunnels are preferred over TCP/WebSocket, and another connection replaces the chosen one only when it is clearly faster at two checks in a row (upstream re-picked the momentary minimum latency every 5 seconds). Addresses of other VPN adapters (Radmin VPN, Hamachi, ZeroTier, Tailscale, NetBird, WireGuard, OpenVPN), Teredo, 6to4 and IPv4 link-local are neither advertised nor used to reach peers.',
          'source':'https://github.com/EasyTier/EasyTier/tree/v2.6.4','files':[]}
for file in sorted(module.rglob('*')):
    if file.is_file():manifest['files'].append({'name':file.relative_to(module).as_posix(),'bytes':file.stat().st_size,'sha256':digest(file.read_bytes())})
(module/'manifest.json').write_text(json.dumps(manifest,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
assert not any(p.name.lower()=='packet.dll' or p.suffix.lower()=='.toml' for p in module.rglob('*'))
archive=args.output/'BeamConnect-0.1.6-windows-x64.zip'
with zipfile.ZipFile(archive,'w',zipfile.ZIP_DEFLATED,compresslevel=9) as z:
    for file in sorted(module.rglob('*')):
        if file.is_file():z.write(file,file.relative_to(stage))
setup=args.output/'BeamConnectSetup-0.1.6.exe'
subprocess.run([args.makensis,'-V2','-INPUTCHARSET','UTF8','-DSTAGE='+str(stage),'-DOUTFILE='+str(setup.resolve()),str(source/'installer.nsi')],check=True)
for file in [archive,setup]:print(file.name,file.stat().st_size,digest(file.read_bytes()),flush=True)
