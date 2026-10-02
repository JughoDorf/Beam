"""Download Qt 6.11.x (MSVC 2022 x64) from the official repository layout
that aqtinstall 3.3.0 does not understand (one folder per arch).

Each archive is verified against the SHA-1 published next to it before it is
extracted. Usage:
    python qt_fetch.py --list
    python qt_fetch.py --install C:\\Users\\me\\Qt [extra.package.names...]
"""
import hashlib
import os
import re
import sys
import urllib.request

import py7zr

VERSION = "6112"
ARCH = "win64_msvc2022_64"
BASE = ("https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/"
        f"qt6_{VERSION}/qt6_{VERSION}_msvc2022_64/")
MAIN = f"qt.qt6.{VERSION}.{ARCH}"


def get(url):
    with urllib.request.urlopen(url, timeout=120) as r:
        return r.read()


def packages():
    xml = get(BASE + "Updates.xml").decode("utf-8")
    result = {}
    for m in re.finditer(r"<PackageUpdate>(.*?)</PackageUpdate>", xml, re.S):
        body = m.group(1)
        field = lambda tag: (re.search(rf"<{tag}>(.*?)</{tag}>", body, re.S) or [None, ""])[1].strip()
        result[field("Name")] = {
            "version": field("Version"),
            "archives": [a.strip() for a in field("DownloadableArchives").split(",") if a.strip()],
        }
    return result


def install(target, names):
    # Archives in the per-arch layout have no "6.11.2/msvc2022_64" prefix.
    target = os.path.join(target, "6.11.2", "msvc2022_64")
    pkgs = packages()
    for name in names:
        info = pkgs[name]
        for archive in info["archives"]:
            url = f"{BASE}{name}/{info['version']}{archive}"
            print("download", archive, flush=True)
            data = get(url)
            want = get(url + ".sha1").decode().split()[0].lower()
            have = hashlib.sha1(data).hexdigest()
            if have != want:
                sys.exit(f"SHA-1 mismatch for {archive}: {have} != {want}")
            path = os.path.join(target, "_download.7z")
            os.makedirs(target, exist_ok=True)
            with open(path, "wb") as f:
                f.write(data)
            with py7zr.SevenZipFile(path, "r") as z:
                z.extractall(target)
            os.remove(path)
    # Relocatable prefix: qmake and qtpaths look here for the install root.
    bin_dir = os.path.join(target, "bin")
    with open(os.path.join(bin_dir, "qt.conf"), "w") as f:
        f.write("[Paths]\nPrefix=..\n")
    print("done:", bin_dir)


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--list":
        pkgs = packages()
        main = pkgs[MAIN]
        print(MAIN, main["version"])
        for a in main["archives"]:
            print("  ", a)
    elif len(sys.argv) > 2 and sys.argv[1] == "--install":
        install(sys.argv[2], [MAIN] + sys.argv[3:])
    else:
        print(__doc__)
