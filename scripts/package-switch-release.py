#!/usr/bin/env python3
"""Package the Switch release directory and zip archive with all required folders."""

import os
import shutil
import zipfile
from pathlib import Path

REQUIRED_SUBDIRS = [
    "patch",
    "firmware",
    "packages",
    "cache",
    "cache/icons",
    "resources",
    "compat",
    "scripts",
    "data/drives/c/sys/install/integrityservices",
    "data/drives/c/system/temp",
    "data/drives/c/data/n-gage",
    "data/drives/d",
    "data/drives/e",
    "data/drives/z",
]


def main() -> None:
    repo_root = Path(__file__).resolve().parent.parent
    dist_dir = repo_root / "dist" / "switch"
    nro_src = dist_dir / "nseka2l1.nro"
    release_dir = dist_dir / "nseka2l1-switch-release"
    app_dir = release_dir / "switch" / "nseka2l1"
    zip_path = dist_dir / "nseka2l1-switch-release.zip"

    if not nro_src.is_file():
        raise FileNotFoundError(f"Missing built NRO: {nro_src}")

    app_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(nro_src, app_dir / "nseka2l1.nro")

    for rel in REQUIRED_SUBDIRS:
        (app_dir / rel).mkdir(parents=True, exist_ok=True)

    patches = sorted((dist_dir / "patch").glob("*"))
    if not patches:
        raise FileNotFoundError("Missing Switch patches")
    for patch in patches:
        if patch.is_file():
            shutil.copy2(patch, app_dir / "patch" / patch.name)

    # Sync 使用说明.txt if present in dist/switch/
    readme_src = dist_dir / "使用说明.txt"
    if readme_src.is_file():
        shutil.copy2(readme_src, release_dir / "使用说明.txt")

    # Include NSP forwarder if built
    fwd_src = dist_dir / "nseka2l1-forwarder.nsp"
    if fwd_src.is_file():
        shutil.copy2(fwd_src, release_dir / "nseka2l1-forwarder.nsp")

    # Build zip preserving empty directories (trailing '/' + DOS directory attr).
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for root, dirs, files in os.walk(release_dir):
            root_path = Path(root)
            rel_root = root_path.relative_to(release_dir)

            for d in sorted(dirs):
                rel_dir = (rel_root / d).as_posix() + "/"
                zinfo = zipfile.ZipInfo(rel_dir)
                zinfo.external_attr = 0x10 << 16
                zf.writestr(zinfo, b"")

            for f in sorted(files):
                file_path = root_path / f
                arcname = (rel_root / f).as_posix()
                zf.write(file_path, arcname)

    print(f"Updated {release_dir}")
    print(f"Packaged {zip_path} ({zip_path.stat().st_size} bytes)")


if __name__ == "__main__":
    main()

