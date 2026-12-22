#!/usr/bin/env python3
"""
Phase 5 fixtures (added next to the existing ones; nothing else is changed):

  ext4.afx   ext4 (4 KiB blocks, journal, extents). Files are written and deleted
             by the real Linux kernel driver (loop mount), so deleted inodes are
             cleared exactly as on a real system.
  ext2.afx   ext2 (1 KiB blocks, classic block maps, no journal) via the kernel driver.
  hfsplus.afx  HFS+ volume built by tools/hfsplus_build.py and checked with Apple's
             fsck.hfsplus (hfsprogs). See that script for why.
  apfs.afx   APFS container made by mkapfs (apfsprogs), empty: used for detection only.

Requires Linux (root) with loop devices, mkfs.ext4/mkfs.ext2, hfsprogs, apfsprogs.
NEVER point this script at a real disk.
"""
import hashlib, os, random, shutil, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "engine", "tests", "fixtures"))
WORK = tempfile.mkdtemp(prefix="arshfix5-")
R = random.Random(20261225)
ROWS = []
MINE = ("ext4.afx", "ext2.afx", "hfsplus.afx", "apfs.afx")

def sh(*cmd, **kw): subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, **kw)
def sha(b): return hashlib.sha256(b).hexdigest()
def rnd(n): return bytes(R.getrandbits(8) for _ in range(n))
def sample(k): return open(os.path.join(OUT, "sample." + k), "rb").read()
def man(*f): ROWS.append("\t".join(str(x) for x in f))

def save_afx(path_img, name):
    data = open(path_img, "rb").read()
    out = bytearray(b"ARSHFIX1") + struct.pack("<QI", len(data), 512)
    runs, i, n, zero = [], 0, len(data) // 512, bytes(512)
    while i < n:
        if data[i*512:(i+1)*512] == zero: i += 1; continue
        j = i
        while j < n and data[j*512:(j+1)*512] != zero: j += 1
        runs.append((i, j - i)); i = j
    out += struct.pack("<Q", len(runs))
    for st, cnt in runs: out += struct.pack("<QI", st, cnt) + data[st*512:(st+cnt)*512]
    open(os.path.join(OUT, name), "wb").write(out)

def tree():
    return {
        "Photos/Holiday Photo 2024.jpg": sample("jpg"),
        "Photos/portrait.png": sample("png"),
        "Docs/Quarterly report.pdf": sample("pdf"),
        "Docs/Letter.docx": sample("docx"),
        "Docs/Budget.xlsx": sample("xlsx"),
        "notes.txt": b"ext notes file\n" * 30,
        "big.bin": rnd(300000),
        "Archive/old/backup.zip": sample("zip"),
        "Videos/clip.mp4": sample("mp4"),
    }
DELETE = ["Photos/Holiday Photo 2024.jpg", "Docs/Quarterly report.pdf", "big.bin", "Videos/clip.mp4"]
DELETE_DIRS = ["Archive"]

def build_ext(name, mkfs_args, size_mb):
    img = os.path.join(WORK, name + ".img"); mnt = os.path.join(WORK, "m_" + name); os.makedirs(mnt)
    with open(img, "wb") as f: f.truncate(size_mb << 20)
    sh(*mkfs_args, img)
    t = tree()
    sh("mount", "-o", "loop", img, mnt)
    try:
        for p, b in t.items():
            full = os.path.join(mnt, p); os.makedirs(os.path.dirname(full), exist_ok=True)
            open(full, "wb").write(b)
        # A sparse file: data, a 1 MiB hole, data.
        with open(os.path.join(mnt, "Docs/sparse.img"), "wb") as f:
            f.write(b"S" * 8192); f.seek(8192 + (1 << 20)); f.write(b"E" * 4096)
        os.sync()
    finally:
        sh("umount", mnt)
    sh("mount", "-o", "loop", img, mnt)
    try:
        for p in DELETE: os.remove(os.path.join(mnt, p))
        for d in DELETE_DIRS: shutil.rmtree(os.path.join(mnt, d))
        os.sync()
    finally:
        sh("umount", mnt)
    save_afx(img, name + ".afx")
    dels = set(DELETE) | {p for p in t if any(p.startswith(d + "/") for d in DELETE_DIRS)}
    for p, b in t.items():
        man(name + ".afx", "file", "\\" + p.replace("/", "\\"), 1 if p in dels else 0, len(b), sha(b))
    sp = b"S" * 8192 + bytes(1 << 20) + b"E" * 4096
    man(name + ".afx", "file", "\\Docs\\sparse.img", 0, len(sp), sha(sp))

def build_hfsplus():
    builder = os.path.join(HERE, "hfsplus_build.py")
    if not os.path.exists(builder): return
    img = os.path.join(WORK, "hfsplus.img")
    rows = subprocess.run([sys.executable, builder, img, OUT], check=True, capture_output=True, text=True).stdout
    r = subprocess.run(["fsck.hfsplus", "-n", "-f", img], capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit("fsck.hfsplus rejected the HFS+ image:\n" + r.stdout + r.stderr)
    save_afx(img, "hfsplus.afx")
    for line in rows.splitlines():
        if line.strip(): ROWS.append("hfsplus.afx\t" + line)

def build_apfs():
    mk = shutil.which("mkapfs")
    if not mk: return
    img = os.path.join(WORK, "apfs.img")
    with open(img, "wb") as f: f.truncate(64 << 20)
    sh(mk, "-L", "ARSHAPFS", img)
    save_afx(img, "apfs.afx")
    man("apfs.afx", "volume", "ARSHAPFS")

def main():
    build_ext("ext4", ["mkfs.ext4", "-q", "-F", "-b", "4096", "-L", "ARSHEXT4"], 32)
    build_ext("ext2", ["mkfs.ext2", "-q", "-F", "-b", "1024", "-L", "ARSHEXT2"], 16)
    build_hfsplus()
    build_apfs()
    mp = os.path.join(OUT, "manifest.tsv")
    keep = [l for l in open(mp).read().splitlines() if l and l.split("\t")[0] not in MINE]
    open(mp, "w").write("\n".join(keep + ROWS) + "\n")
    shutil.rmtree(WORK, ignore_errors=True)
    print("phase 5 fixtures written to", OUT)

if __name__ == "__main__":
    main()
