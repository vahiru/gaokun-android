#!/usr/bin/env python3
"""Fetch gk3boot.efi, fastboot.img and version from the gk3boot release pinned in
prebuilt-gk3boot/gk3boot.lock of the device tree into that directory, which git ignores.

The lock pins the version, the commit and the sha256 of both binaries; the commit must be the
revision of bootable/gk3boot in manifests/local_manifest_gaokun3.xml (libgk3core is built from
that checkout) and the commit the release was built from (its `commit` asset, kept next to the
binaries). Every download is checked before it replaces anything.

usage: python3 scripts/fetch-gk3boot.py [--check] OUTDIR
  OUTDIR   the device tree's prebuilt-gk3boot/ (<source tree>/device/huawei/gaokun3/prebuilt-gk3boot),
           which holds gk3boot.lock
  --check  only verify what is there; exit 1 if anything is missing or different
"""
import hashlib
import os
import re
import sys
import tempfile
import urllib.request
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MANIFEST = os.path.join(ROOT, "manifests/local_manifest_gaokun3.xml")
URL = "https://github.com/gaokun3-dev/gk3boot/releases/download/v{version}/{name}"
BINARIES = ("gk3boot.efi", "fastboot.img")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def read_lock(path):
    lock = {}
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                key, sep, value = line.partition("=")
                if not sep:
                    sys.exit(f"{path}: not key=value: {line}")
                lock[key.strip()] = value.strip()
    v = lock.get("version", "")
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+(-rc\.[0-9]+)?", v):
        sys.exit(f"{path}: version must be a release version like 0.2.1, not {v!r}")
    if not re.fullmatch(r"[0-9a-f]{40}", lock.get("commit", "")):
        sys.exit(f"{path}: commit must be a full commit id")
    for name in BINARIES:
        if not re.fullmatch(r"[0-9a-f]{64}", lock.get(name, "")):
            sys.exit(f"{path}: {name} must be a sha256")
    return lock


def manifest_revision():
    for p in ET.parse(MANIFEST).getroot().iter("project"):
        if p.get("path") == "bootable/gk3boot":
            return p.get("revision")
    sys.exit(f"{MANIFEST} has no bootable/gk3boot")


def download(url, dest_dir, want):
    fd, tmp = tempfile.mkstemp(dir=dest_dir, prefix=".gk3boot-")
    try:
        with os.fdopen(fd, "wb") as f, urllib.request.urlopen(url, timeout=120) as r:
            while block := r.read(1 << 20):
                f.write(block)
        got = sha256(tmp)
        if got != want:
            sys.exit(f"{url}: downloaded sha256 {got}, expected {want}")
        os.chmod(tmp, 0o644)
        return tmp
    except BaseException:
        os.unlink(tmp)
        raise


def write_text(out, name, text):
    fd, tmp = tempfile.mkstemp(dir=out, prefix=".gk3boot-")
    with os.fdopen(fd, "w") as f:
        f.write(text)
    os.chmod(tmp, 0o644)
    os.replace(tmp, os.path.join(out, name))


def main():
    args = sys.argv[1:]
    check = "--check" in args
    args = [a for a in args if a != "--check"]
    if len(args) != 1 or args[0].startswith("-"):
        sys.exit(__doc__.split("\n\n")[-1].strip())
    out = os.path.abspath(args[0])
    if not os.path.isfile(os.path.join(out, "gk3boot.lock")):
        sys.exit(f"{out} has no gk3boot.lock: OUTDIR must be the device tree's prebuilt-gk3boot/")
    lock = read_lock(os.path.join(out, "gk3boot.lock"))
    rev = manifest_revision()
    if rev != lock["commit"]:
        sys.exit(f"gk3boot.lock pins commit {lock['commit']}, the manifest pins bootable/gk3boot at {rev}")
    version = lock["version"]
    bad = []
    for name in BINARIES:
        path = os.path.join(out, name)
        if os.path.isfile(path) and sha256(path) == lock[name]:
            continue
        if check:
            bad.append(f"{name}: {'different' if os.path.exists(path) else 'missing'}")
            continue
        os.makedirs(out, exist_ok=True)
        os.replace(download(URL.format(version=version, name=name), out, lock[name]), path)
        print(f"{name}: fetched")
    # The release's commit asset: the binaries come from the commit that the lock and the manifest pin.
    cpath = os.path.join(out, "commit")
    want = lock["commit"] + "\n"
    if not (os.path.isfile(cpath) and open(cpath).read() == want):
        if check:
            bad.append("commit: missing or different")
        else:
            url = URL.format(version=version, name="commit")
            with urllib.request.urlopen(url, timeout=120) as r:
                got = r.read(100).decode("ascii", "replace")
            if got != want:
                sys.exit(f"{url} says {got.strip()!r}, gk3boot.lock pins {lock['commit']}")
            write_text(out, "commit", want)
    vpath = os.path.join(out, "version")
    text = version + "\n"
    if not (os.path.isfile(vpath) and open(vpath).read() == text):
        if check:
            bad.append("version: missing or different")
        else:
            write_text(out, "version", text)
    if bad:
        sys.exit(f"gk3boot {version} in {out}: " + "; ".join(bad))
    print(f"gk3boot {version}: OK")


if __name__ == "__main__":
    main()
