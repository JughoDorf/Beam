# Compact Windows packages without changing streaming binaries or user state.
param([Parameter(Mandatory=$true)][string]$StageRoot, [switch]$RustClient)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$sourceRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$expectedStage = [IO.Path]::GetFullPath((Join-Path $sourceRoot 'cmake-build-release/beam2-stage'))
$clientRoot = [IO.Path]::GetFullPath((Join-Path $sourceRoot '../client'))
$clientStage = [IO.Path]::GetFullPath((Join-Path $clientRoot 'build/client-installer-stage'))
$stage = (Resolve-Path -LiteralPath $StageRoot).ProviderPath.TrimEnd('\','/')
$clientOnly = [string]::Equals($stage, $clientStage, [StringComparison]::OrdinalIgnoreCase)
if (!$clientOnly -and ![string]::Equals($stage, $expectedStage, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Only the fixed, generated beam2-stage or client-installer-stage directory may be pruned.'
}
$stageSource = if ($clientOnly) {$clientRoot} else {$sourceRoot}
$stageBuild = if ($clientOnly) {Join-Path $clientRoot 'build'} else {Join-Path $sourceRoot 'cmake-build-release'}
foreach ($ancestor in @($stageSource,$stageBuild,$stage)) {
    if (((Get-Item -LiteralPath $ancestor -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
        throw "Linked stage ancestor: $ancestor"
    }
}
function Get-StagedPath([string]$relative) {
    $path = [IO.Path]::GetFullPath((Join-Path $stage $relative))
    if (!$path.StartsWith($stage + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Path leaves stage: $relative"
    }
    if (Test-Path -LiteralPath $path) {
        $item = Get-Item -LiteralPath $path -Force
        if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {throw "Linked stage entry: $path"}
        if ($item.PSIsContainer) {
            foreach ($child in Get-ChildItem -LiteralPath $path -Force -Recurse) {
                if (($child.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {throw "Linked stage child: $($child.FullName)"}
            }
        }
    }
    return $path
}
$components = if ($clientOnly) {@('client')} else {@('client','server')}
$requiredBinaries = @('client/Beam.exe')
if (!$clientOnly) {$requiredBinaries += 'server/beam-server.exe'}
foreach ($relative in $requiredBinaries) {
    if (!(Test-Path -LiteralPath (Get-StagedPath $relative) -PathType Leaf)) {throw 'Incomplete stage'}
}
# PE normal and delay imports: fail instead of removing a newly used DLL.
Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Text;
using System.Collections.Generic;
public static class BeamPackageImports {
    public static string[] Read(string path) {
        byte[] b=File.ReadAllBytes(path);
        Func<int,int,bool> valid=(p,n)=>p>=0 && n>=0 && p<=b.Length-n;
        Func<int,ushort> u16=p=>{if(!valid(p,2))throw new InvalidDataException(path);return BitConverter.ToUInt16(b,p);};
        Func<int,uint> u32=p=>{if(!valid(p,4))throw new InvalidDataException(path);return BitConverter.ToUInt32(b,p);};
        if(u16(0)!=0x5a4d)throw new InvalidDataException(path);
        int pe=checked((int)u32(0x3c));if(u32(pe)!=0x4550)throw new InvalidDataException(path);
        int count=u16(pe+6), optSize=u16(pe+20), opt=pe+24, sections=opt+optSize;
        bool x64=u16(opt)==0x20b;if(!x64&&u16(opt)!=0x10b)throw new InvalidDataException(path);
        int dirs=opt+(x64?112:96), dirCount=checked((int)u32(opt+(x64?108:92)));
        ulong imageBase=x64?BitConverter.ToUInt64(b,opt+24):u32(opt+28);
        Func<uint,int> offset=rva=>{
            for(int i=0;i<count;i++){
                int s=sections+40*i;uint va=u32(s+12), size=Math.Max(u32(s+8),u32(s+16));
                if(rva>=va && (ulong)rva<(ulong)va+size)return checked((int)(u32(s+20)+rva-va));
            }
            if(rva<u32(opt+60))return checked((int)rva);
            throw new InvalidDataException("Invalid RVA: "+path);
        };
        Func<uint,string> name=rva=>{
            int p=offset(rva),end=p;while(valid(end,1)&&b[end]!=0&&end-p<512)end++;
            if(!valid(end,1)||b[end]!=0)throw new InvalidDataException(path);
            return Encoding.ASCII.GetString(b,p,end-p);
        };
        var result=new List<string>();
        foreach(int index in new[]{1,13}){
            if(index>=dirCount||dirs+index*8+8>sections)continue;
            uint rva=u32(dirs+index*8);if(rva==0)continue;
            int start=offset(rva), stride=index==1?20:32;
            for(int i=0;i<4096;i++){
                int d=checked(start+i*stride);uint nr=u32(d+(index==1?12:4));if(nr==0)break;
                if(index==13&&(u32(d)&1)==0)nr=checked((uint)((ulong)nr-imageBase));
                result.Add(name(nr));if(i==4095)throw new InvalidDataException(path);
            }
        }
        return result.ToArray();
    }
}
'@
$before = @{}
foreach ($component in $components) {
    $before[$component] = (Get-ChildItem -LiteralPath (Get-StagedPath $component) -File -Recurse | Measure-Object Length -Sum).Sum
}
# Deployed but never loaded on Windows: FFmpeg's demuxer library; libssl (Qt uses Schannel and
# ships no OpenSSL TLS plugin; libcrypto stays); VC++ runtime parts no binary imports
# (C++/CX, Concurrency Runtime, C++20 atomic wait, C11 threads, codecvt IDs).
$unusedDlls = @('avformat-63.dll','vccorlib140.dll','concrt140.dll',
    'msvcp140_atomic_wait.dll','vcruntime140_threads.dll','msvcp140_codecvt_ids.dll')
if (!$RustClient) {
    $unusedDlls += 'libssl-3-x64.dll'
    if (Test-Path -LiteralPath (Get-StagedPath 'client/tls/qopensslbackend.dll')) {throw 'The OpenSSL TLS plugin would load libssl'}
}
$binaries = Get-ChildItem -LiteralPath (Get-StagedPath 'client') -File -Recurse | Where-Object {$_.Extension -in '.exe','.dll'}
foreach ($binary in $binaries | Where-Object {$_.Name -notin $unusedDlls}) {
    foreach ($import in [BeamPackageImports]::Read($binary.FullName)) {
        if ($import -in $unusedDlls) {throw "Cannot remove $import; imported by $($binary.Name)"}
    }
}
# Match Moonlight's deployment: Material with Basic fallback, no other styles.
$removeDirectories = @('client/qml/QtQuick/Controls/Fusion','client/qml/QtQuick/Controls/Imagine',
    'client/qml/QtQuick/Controls/Universal','client/qml/QtQuick/Controls/Windows',
    'client/qml/QtQuick/Controls/FluentWinUI3','client/qml/QtQuick/NativeStyle',
    'client/translations')
# App translations are embedded :/languages/qml_*; external qt_*.qm are never loaded.
foreach ($relative in $removeDirectories) {
    $path=Get-StagedPath $relative
    if (Test-Path -LiteralPath $path) {Remove-Item -LiteralPath $path -Recurse -Force}
}
# qmltypes provide IDE type metadata, not QML runtime definitions (keep qmldir/QML).
$qml = Get-StagedPath 'client/qml'
if (Test-Path -LiteralPath $qml -PathType Container) {
    foreach ($file in Get-ChildItem -LiteralPath $qml -File -Recurse -Filter '*.qmltypes') {
        $relative=$file.FullName.Substring($stage.Length+1)
        Remove-Item -LiteralPath (Get-StagedPath $relative) -Force
    }
}
foreach ($name in $unusedDlls) {
    $path=Get-StagedPath ('client/'+$name)
    if (Test-Path -LiteralPath $path) {Remove-Item -LiteralPath $path -Force}
}
# Windows tray uses ICO; these status SVG/PNG variants belong to Linux/macOS. The web panel
# serves only beam.ico and logo-beam-45.png: the 1 MB raster SVG and the large PNG are unused.
foreach ($name in $(if (!$clientOnly) {@('beam-playing','beam-pausing','beam-locked')})) {
    foreach ($suffix in @('.svg','.png','-16.png','-45.png')) {
        $path=Get-StagedPath ('server/assets/web/images/'+$name+$suffix)
        if (Test-Path -LiteralPath $path) {Remove-Item -LiteralPath $path -Force}
    }
}
foreach ($name in $(if (!$clientOnly) {@('logo-beam.svg','beam.png')})) {
    $path=Get-StagedPath ('server/assets/web/images/'+$name)
    if (Test-Path -LiteralPath $path) {Remove-Item -LiteralPath $path -Force}
}
foreach ($component in $components) {
    $after=(Get-ChildItem -LiteralPath (Get-StagedPath $component) -File -Recurse | Measure-Object Length -Sum).Sum
    Write-Host ('RUNTIME: '+$component+' before='+$before[$component]+' after='+$after+' removed='+($before[$component]-$after))
}
