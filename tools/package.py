#!/usr/bin/env python3
"""Release zips for GunMetalHFR (run by the GunMetalHFRPackage target in release builds).

    package.py RELEASE_DIR OUT_DIR VERSION EXE_SHA256

Writes GunMetalHFR-release.json (SHA-256 of every shipped file) into RELEASE_DIR, then
    GunMetalHFR-<version>-plugin-only.zip   plugin, INI, README, license, manifest
    GunMetalHFR-<version>-with-loader.zip   the same plus Ultimate ASI Loader (winmm.dll)
    SHA256SUMS.txt                          checksums of both zips
into OUT_DIR. Entries carry a fixed date and no owner or access-time fields, so the same
inputs always give byte-identical zips.
"""
import hashlib
import json
import sys
import zipfile
from pathlib import Path

PLUGIN = ["GunMetalHFR.asi", "GunMetalHFR.ini", "GunMetalHFR-README.txt", "GunMetalHFR-LICENSE.txt"]
LOADER = ["winmm.dll", "Ultimate-ASI-Loader-LICENSE.txt", "Ultimate-ASI-Loader-NOTICE.txt"]
LOADER_VERSION = "9.7.4"
MANIFEST = "GunMetalHFR-release.json"
DATE = (2026, 1, 1, 0, 0, 0)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write_zip(path: Path, release: Path, names: list[str]) -> None:
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name in names:
            info = zipfile.ZipInfo(name, DATE)
            info.create_system = 0          # MS-DOS: no Unix owner/mode fields
            info.external_attr = 0x20       # archive bit
            info.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(info, (release / name).read_bytes(), compresslevel=9)


def main() -> int:
    if len(sys.argv) != 5:
        print(__doc__, file=sys.stderr)
        return 2
    release, out, version, exe_sha = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3], sys.argv[4]
    missing = [n for n in PLUGIN + LOADER if not (release / n).is_file()]
    if missing:
        print(f"package.py: missing in {release}: {', '.join(missing)}", file=sys.stderr)
        return 1

    manifest = {
        "manifest_format": 2,
        "name": "GunMetalHFR",
        "version": version,
        "target": "windows-x86",
        "compatibility": {
            "policy": "gunmetal-gog-x86-signatures-v1",
            "tested_baseline_gunmetal.exe_sha256": exe_sha,
        },
        "files": [{"path": n, "sha256": sha256(release / n)} for n in PLUGIN],
        "optional_loader": {
            "name": "Ultimate ASI Loader",
            "version": LOADER_VERSION,
            "files": [{"path": n, "sha256": sha256(release / n)} for n in LOADER],
        },
    }
    (release / MANIFEST).write_text(json.dumps(manifest, indent=2) + "\n", newline="\n")

    out.mkdir(parents=True, exist_ok=True)
    zips = {
        f"GunMetalHFR-{version}-plugin-only.zip": PLUGIN + [MANIFEST],
        f"GunMetalHFR-{version}-with-loader.zip": PLUGIN + [MANIFEST] + LOADER,
    }
    sums = []
    for name, files in zips.items():
        write_zip(out / name, release, files)
        sums.append(f"{sha256(out / name)}  {name}\n")
    (out / "SHA256SUMS.txt").write_text("".join(sums), newline="\n")
    print("".join(sums), end="")
    return 0


if __name__ == "__main__":
    sys.exit(main())
