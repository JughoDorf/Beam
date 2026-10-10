"""Render the BeamSetup artwork (art.html) to the 24-bit BMP files NSIS needs.

  python make_art.py [preview-folder]   (needs Google Chrome and Windows PowerShell; run when the design changes)

Writes wizard.bmp (welcome/finish side panel, 328x628 = 2x of 164x314) and header.bmp
(inner page header, 300x114 = 2x of 150x57). Fonts and the logo are copied next to a temporary
copy of the page, so the repository path (which may contain non-ASCII characters) is not used
in file URLs.
"""
import shutil, subprocess, sys, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SERVER = HERE.parents[3]
SITE_FONTS = SERVER.parent.parent / 'Beam-Site' / 'assets' / 'fonts'
CHROME = Path(r'C:\Program Files\Google\Chrome\Application\chrome.exe')
TARGETS = {'wizard': (328, 628), 'header': (300, 114)}

TO_BMP = r'''
Add-Type -AssemblyName System.Drawing
$src = [System.Drawing.Image]::FromFile($args[0])
$bmp = New-Object System.Drawing.Bitmap($src.Width, $src.Height, [System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.DrawImage($src, 0, 0, $src.Width, $src.Height)
$g.Dispose(); $src.Dispose()
$bmp.Save($args[1], [System.Drawing.Imaging.ImageFormat]::Bmp)
$bmp.Dispose()
'''


def main():
    preview = Path(sys.argv[1]) if len(sys.argv) > 1 else None
    if preview:
        preview.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='beam-art-') as temp:
        temp = Path(temp)
        shutil.copy(HERE / 'art.html', temp / 'art.html')
        shutil.copy(SERVER / 'beam.png', temp / 'beam.png')
        shutil.copytree(SITE_FONTS, temp / 'fonts')
        script = temp / 'to-bmp.ps1'
        script.write_text(TO_BMP, encoding='utf-8')
        for name, (width, height) in TARGETS.items():
            png = temp / f'{name}.png'
            subprocess.run([str(CHROME), '--headless=new', '--disable-gpu', '--hide-scrollbars', '--no-first-run',
                            f'--user-data-dir={temp / "profile"}', f'--window-size={width},{height}',
                            '--force-device-scale-factor=1', '--virtual-time-budget=3000', f'--screenshot={png}',
                            (temp / 'art.html').as_uri() + '#' + name], check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=90)
            subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', str(script), str(png),
                            str(HERE / f'{name}.bmp')], check=True)
            if preview:
                shutil.copy(png, preview / f'{name}.png')
            print(HERE / f'{name}.bmp')


if __name__ == '__main__':
    main()
