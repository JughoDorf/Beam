"""Stage public client runtime files and compile the standalone NSIS installer."""
from pathlib import Path
import argparse, os, re, shutil, subprocess

repo=Path(__file__).resolve().parents[2]
version=(repo/'app/version.txt').read_text(encoding='utf-8-sig').strip()
assert re.fullmatch(r'\d+\.\d+\.\d+',version)
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--makensis',default=os.environ.get('MAKENSIS') or shutil.which('makensis') or str(Path.home()/'msys64/ucrt64/bin/makensis.exe'))
parser.add_argument('--easytier-module',type=Path,help='Verified EasyTier module directory to include as an optional ID component')
args=parser.parse_args()
deploy=repo/'build/deploy-x64-release'
assert (deploy/'Beam.exe').is_file(), 'Run scripts/beam/build.bat first'
build=(repo/'build').resolve()
stage=(build/'client-installer-stage').resolve()
# Verify the final absolute target before recursively replacing our staging copy.
assert stage.parent==build and stage.name=='client-installer-stage'
if stage.exists(): shutil.rmtree(stage)
shutil.copytree(deploy,stage/'client',ignore=shutil.ignore_patterns('Beam','Moonlight Game Streaming Project','cache','boxart','portable.dat','*.log','*.ini','*.pem','*.key'))
for path in (stage/'client').rglob('*'):
    assert path.name not in ['Beam.ini','portable.dat']
licenses=stage/'client/licenses';licenses.mkdir(exist_ok=True)
shutil.copyfile(repo/'LICENSE',licenses/'Beam-Moonlight-GPL.txt')
pruner=repo.parent/'server/scripts/beam/prune-runtime.ps1'
assert pruner.is_file(), 'Use the complete Beam repository for packaging'
subprocess.run(['powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File',str(pruner),'-StageRoot',str(stage)],check=True)
shutil.copyfile(repo/'app/moonlight.ico',stage/'beam.ico')
if args.easytier_module:
    subprocess.run([os.sys.executable,str(repo.parent/'common/easytier/stage-runtime.py'),
                    '--source',str(args.easytier_module.resolve()),'--destination',str(stage/'easytier')],check=True)
out=build/f'BeamClientSetup-{version}.exe'
subprocess.run([args.makensis,'-V2','-INPUTCHARSET','UTF8',f'-DVERSION={version}',f'-DSTAGE={stage}',f'-DOUTFILE={out}',str(repo/'scripts/beam/installer/client.nsi')],check=True)
print('INSTALLER OK:',out,flush=True)
