#!/usr/bin/env python3
"""Fetch the preinstalled Chinese input method, fcitx5-android, from its GitHub release
into the device tree's prebuilt-apps/fcitx5/, which git ignores.

The release and its sha256 are pinned here and in fcitx5-android-arm64-v8a.apk.sha256 next to
the APK (prebuilt-apps/fcitx5/README.md); the download is checked against both before it
replaces anything.

usage: python3 scripts/fetch-fcitx5.py [--check] OUTDIR
  OUTDIR   the device tree's prebuilt-apps/fcitx5/ (<source tree>/device/huawei/gaokun3/prebuilt-apps/fcitx5),
           which holds fcitx5-android-arm64-v8a.apk.sha256
  --check  only verify what is there; exit 1 if it is missing or different
"""
import hashlib
import os
import sys
import tempfile
import urllib.request

URL = ("https://github.com/fcitx5-android/fcitx5-android/releases/download/0.1.3/"
       "org.fcitx.fcitx5.android-0.1.3-0-g048f581c-arm64-v8a-release.apk")
SHA256 = "8e5de1036aea1f55895b39b4fc25a2d563e7b0663fa2708c86598f81768b106d"
NAME = "fcitx5-android-arm64-v8a.apk"


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def main():
    args = sys.argv[1:]
    check = "--check" in args
    args = [a for a in args if a != "--check"]
    if len(args) != 1 or args[0].startswith("-"):
        sys.exit(__doc__.split("\n\n")[-1].strip())
    out = os.path.abspath(args[0])
    pinned = os.path.join(out, NAME + ".sha256")
    if not os.path.isfile(pinned):
        sys.exit(f"{out} has no {NAME}.sha256: OUTDIR must be the device tree's prebuilt-apps/fcitx5/")
    with open(pinned) as f:
        if f.read().split()[0] != SHA256:
            sys.exit(f"{pinned} disagrees with the sha256 in this script")
    apk = os.path.join(out, NAME)
    if os.path.isfile(apk) and sha256(apk) == SHA256:
        print(f"{NAME}: OK")
        return
    if check:
        sys.exit(f"{NAME}: {'different' if os.path.exists(apk) else 'missing'} in {out}")
    os.makedirs(out, exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=out, prefix=".fcitx5-")
    try:
        with os.fdopen(fd, "wb") as f, urllib.request.urlopen(URL, timeout=120) as r:
            while block := r.read(1 << 20):
                f.write(block)
        got = sha256(tmp)
        if got != SHA256:
            sys.exit(f"{NAME}: downloaded sha256 {got}, expected {SHA256}")
        os.chmod(tmp, 0o644)
        os.replace(tmp, apk)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)
    print(f"{NAME}: fetched")


if __name__ == "__main__":
    main()
