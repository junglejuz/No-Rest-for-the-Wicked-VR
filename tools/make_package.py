import hashlib
import os
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERSION = "0.1.0"
ZIP_NAME = f"NrtwVR-{VERSION}.zip"
DIST_DIR = os.path.join(ROOT, "dist")
ZIP_PATH = os.path.join(DIST_DIR, ZIP_NAME)

BUILD_OUT = os.path.join(ROOT, "build", "out")
OPENXR_LOADER = os.environ.get("OPENXR_LOADER") or os.path.join(ROOT, "..", "wolongvr", "build", "openxr_loader.dll")

# Exact zip layout (no top-level folder inside; forward slashes only )
ENTRIES = [
    (os.path.join(ROOT, "install", "Install-NrtwVR.bat"),    "Install-NrtwVR.bat",              True),
    (os.path.join(ROOT, "install", "Install-NrtwVR.ps1"),    "Install-NrtwVR.ps1",              False),
    (os.path.join(ROOT, "install", "Uninstall-NrtwVR.bat"),  "Uninstall-NrtwVR.bat",            True),
    (os.path.join(ROOT, "install", "Uninstall-NrtwVR.ps1"),  "Uninstall-NrtwVR.ps1",            False),
    (os.path.join(ROOT, "README.md"),                            "README.md",                           False),
    (os.path.join(ROOT, "LICENSE"),                              "LICENSE",                             False),
    (os.path.join(ROOT, "THIRD-PARTY-NOTICES.txt"),              "THIRD-PARTY-NOTICES.txt",             False),
    (os.path.join(BUILD_OUT, "winhttp.dll"),                     "files/winhttp.dll",                   False),
    (os.path.join(BUILD_OUT, "NrtwVR", "NrtwVRNative.dll"), "files/NrtwVR/NrtwVRNative.dll", False),
    (OPENXR_LOADER,                                              "files/NrtwVR/openxr_loader.dll",  False),
    (os.path.join(ROOT, "install", "files", "NrtwVR.ini"),   "files/NrtwVR/NrtwVR.ini",     True),
    (os.path.join(ROOT, "install", "files", "NrtwVR-Launch-VR.bat"), "files/NrtwVR-Launch-VR.bat", True),
] + [(os.path.join(ROOT, "licenses", n), "licenses/" + n, False) for n in sorted(os.listdir(os.path.join(ROOT, "licenses")))]

def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest().upper()

def main() -> int:
    os.makedirs(DIST_DIR, exist_ok=True)
    for src, arc, _ in ENTRIES:
        if not os.path.isfile(src):
            print(f"ERROR: Missing source file: {src}", file=sys.stderr)
            return 1
        if "\\" in arc:
            print(f"ERROR: Backslash in archive entry name: {arc}", file=sys.stderr)
            return 1

    with zipfile.ZipFile(ZIP_PATH, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for src, arc, force_crlf in ENTRIES:
            with open(src, "rb") as f:
                data = f.read()
            if force_crlf:
                data = data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
            zi = zipfile.ZipInfo(arc)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zf.writestr(zi, data)

    # Verify zip integrity and forward-slash-only entries 
    with zipfile.ZipFile(ZIP_PATH, "r") as zf:
        bad = zf.testzip()
        if bad is not None:
            print(f"ERROR: Corrupt zip entry: {bad}", file=sys.stderr)
            return 1
        names = zf.namelist()
        for n in names:
            if "\\" in n:
                print(f"ERROR: Backslash found in zip entry: {n}", file=sys.stderr)
                return 1
        print(f"OK: {ZIP_PATH} ({os.path.getsize(ZIP_PATH):,} bytes, {len(names)} entries)")
        print(f"SHA256: {sha256_file(ZIP_PATH)}")

    # Verify with Windows tar -tvf
    r = subprocess.run([os.path.join(os.environ["SystemRoot"], "System32", "tar.exe"), "-tvf", ZIP_PATH], capture_output=True, text=True)
    if r.returncode != 0:
        print(f"ERROR: tar -tvf failed: {r.stderr}", file=sys.stderr)
        return 1
    print(r.stdout.strip())
    return 0

if __name__ == "__main__":
    sys.exit(main())
