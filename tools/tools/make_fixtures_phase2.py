#!/usr/bin/env python3
"""
Phase 2 fixtures (added next to the originals; existing fixtures are not touched):

  ntfs_adv.afx  NTFS with LZNT1-compressed files and alternate data streams,
                written and deleted through the real ntfs-3g driver.
  fat16.afx     FAT16 volume (mkfs.vfat -F 16 + mtools), files deleted with mdel/mdeltree.
  fat12.afx     FAT12 volume (mkfs.vfat -F 12).
  lost_disk.afx MBR disk whose table lists only one partition; an exFAT volume and
                an NTFS volume (primary boot sector destroyed) are present but "lost".

Requires Linux (root): mkntfs, ntfs-3g, mkfs.vfat, mtools, sfdisk.
Rows for these fixtures are replaced in manifest.tsv. NEVER point this at a real disk.
"""
import hashlib, os, random, shutil, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "engine", "tests", "fixtures"))
WORK = tempfile.mkdtemp(prefix="arshfix2-")
R = random.Random(20261221)
ROWS = []
MINE = ("ntfs_adv.afx", "fat16.afx", "fat12.afx", "lost_disk.afx")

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

# ------------------------------------------------------------------ NTFS: compression + streams
def build_ntfs_adv():
    img = os.path.join(WORK, "ntfs_adv.img"); mnt = os.path.join(WORK, "m"); os.makedirs(mnt)
    with open(img, "wb") as f: f.truncate(24 << 20)
    sh("mkntfs", "-F", "-Q", "-q", "-c", "4096", "-L", "ARSHADV", img)
    text = ("ARSH compressed report line %05d: the quick brown fox jumps over the lazy dog.\r\n" * 1).encode()
    report = b"".join(text.replace(b"%05d", b"%05d" % i) for i in range(3000))          # very compressible
    mix = (b"A" * 70000) + rnd(70000) + bytes(140000) + (b"xyz" * 30000)               # compressed, stored, sparse units
    files = {
        "Comp/report.txt": report,
        "Comp/mixed.bin": mix,
        "Comp/Budget.xlsx": sample("xlsx"),
        "Comp/tiny.txt": b"tiny resident text\n",
        "plain.txt": b"main stream of plain.txt\n" * 4,
        "Docs/Letter.docx": sample("docx"),
    }
    streams = {
        "plain.txt:secret.txt": b"hidden stream contents\n" * 3,          # resident stream
        "plain.txt:payload.bin": rnd(40000),                               # non-resident stream
        "Docs/Letter.docx:Zone.Identifier": b"[ZoneTransfer]\r\nZoneId=3\r\n",
    }
    sh("ntfs-3g", "-o", "compression,streams_interface=windows", img, mnt)
    os.makedirs(os.path.join(mnt, "Comp")); os.makedirs(os.path.join(mnt, "Docs"))
    os.setxattr(os.path.join(mnt, "Comp"), "system.ntfs_attrib_be", (0x800).to_bytes(4, "big"))  # FILE_ATTRIBUTE_COMPRESSED
    for p, b in files.items(): open(os.path.join(mnt, p), "wb").write(b)
    for p, b in streams.items(): open(os.path.join(mnt, p), "wb").write(b)
    os.sync(); sh("umount", mnt)
    deleted = {"Comp/report.txt", "Comp/mixed.bin", "plain.txt"}
    sh("ntfs-3g", "-o", "compression,streams_interface=windows", img, mnt)
    for p in deleted: os.remove(os.path.join(mnt, p))
    os.sync(); sh("umount", mnt)
    save_afx(img, "ntfs_adv.afx")
    for p, b in files.items():
        man("ntfs_adv.afx", "file", "\\" + p.replace("/", "\\"), 1 if p in deleted else 0, len(b), sha(b))
    for p, b in streams.items():
        base = p.split(":")[0]
        man("ntfs_adv.afx", "stream", "\\" + p.replace("/", "\\"), 1 if base in deleted else 0, len(b), sha(b))
    return img

# ------------------------------------------------------------------ FAT16 / FAT12
def build_fat(bits, size_mb, name):
    img = os.path.join(WORK, name.replace(".afx", ".img"))
    with open(img, "wb") as f: f.truncate(size_mb << 20)
    sh("mkfs.vfat", "-F", str(bits), "-n", "ARSHFAT%d" % bits, img)
    env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
    big = rnd(150000 if bits == 16 else 40000)
    tree = {
        "Photos/Holiday Photo 2024.jpg": sample("jpg"),
        "Docs/Quarterly report.pdf": sample("pdf"),
        "Docs/Letter.docx": sample("docx"),
        "notes.txt": b"FAT%d notes file\r\n" % bits * 20,
        "big.bin": big,
        "Archive/old/backup.zip": sample("zip"),
    }
    deleted_files = ["Photos/Holiday Photo 2024.jpg", "Docs/Quarterly report.pdf", "big.bin"]
    deleted_dirs = ["Archive"]
    made = set()
    for p in tree:
        parts = os.path.dirname(p).split("/") if os.path.dirname(p) else []
        for i in range(1, len(parts) + 1):
            sub = "/".join(parts[:i])
            if sub not in made: sh("mmd", "-i", img, "::/" + sub, env=env); made.add(sub)
    for p, b in tree.items():
        src = os.path.join(WORK, "src.bin"); open(src, "wb").write(b)
        sh("mcopy", "-i", img, src, "::/" + p, env=env)
    for p in deleted_files: sh("mdel", "-i", img, "::/" + p, env=env)
    for d in deleted_dirs: sh("mdeltree", "-i", img, "::/" + d, env=env)
    save_afx(img, name)
    dels = set(deleted_files) | {p for p in tree if any(p.startswith(d + "/") for d in deleted_dirs)}
    for p, b in tree.items():
        man(name, "file", "\\" + p.replace("/", "\\"), 1 if p in dels else 0, len(b), sha(b))
    return img

# ------------------------------------------------------------------ lost partitions
def load_afx(name):
    raw = open(os.path.join(OUT, name), "rb").read()
    total, sector, runs = struct.unpack_from("<QIQ", raw, 8)
    img = bytearray(total); p = 28
    for _ in range(runs):
        st, cnt = struct.unpack_from("<QI", raw, p); p += 12
        img[st*sector:(st+cnt)*sector] = raw[p:p+cnt*sector]; p += cnt * sector
    return bytes(img)

def build_lost(fat16_img):
    disk = os.path.join(WORK, "lost.img")
    size = 96 << 20
    with open(disk, "wb") as f: f.truncate(size)
    fat16 = open(fat16_img, "rb").read()
    exfat = load_afx("exfat.afx")
    ntfs = bytearray(load_afx("ntfs.afx"))
    p1 = 1 << 20
    p_ex = p1 + len(fat16) + (2 << 20)
    p_nt = p_ex + len(exfat) + (1 << 20)
    assert p_nt + len(ntfs) <= size
    subprocess.run(["sfdisk", "-q", disk], input="label: dos\nstart=%d, size=%d, type=6\n" % (p1 // 512, len(fat16) // 512),
                   check=True, text=True, stdout=subprocess.DEVNULL)
    ntfs[0:512] = bytes(512)  # destroyed primary NTFS boot sector: only the backup at the end survives
    with open(disk, "r+b") as f:
        f.seek(p1); f.write(fat16)
        f.seek(p_ex); f.write(exfat)
        f.seek(p_nt); f.write(ntfs)
    save_afx(disk, "lost_disk.afx")
    man("lost_disk.afx", "lostpart", p1, len(fat16), "FAT16", "boot sector", 1)
    man("lost_disk.afx", "lostpart", p_ex, len(exfat), "exFAT", "boot sector", 0)
    man("lost_disk.afx", "lostpart", p_nt, len(ntfs), "NTFS", "backup boot sector", 0)

def main():
    build_ntfs_adv()
    f16 = build_fat(16, 32, "fat16.afx")
    build_fat(12, 4, "fat12.afx")
    build_lost(f16)
    mp = os.path.join(OUT, "manifest.tsv")
    keep = [l for l in open(mp).read().splitlines() if l and l.split("\t")[0] not in MINE]
    open(mp, "w").write("\n".join(keep + ROWS) + "\n")
    shutil.rmtree(WORK, ignore_errors=True)
    print("phase 2 fixtures written to", OUT)

if __name__ == "__main__":
    main()
