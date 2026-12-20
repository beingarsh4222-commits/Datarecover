#!/usr/bin/env python3
"""
Generates the synthetic test fixtures used by the GoogleTest suite.

Requires Linux (root) with: mkntfs + ntfs-3g, mkfs.vfat + mtools,
mkfs.exfat + exfat-fuse + losetup, sgdisk, sfdisk, rar, 7z, ffmpeg, Pillow.

Every filesystem image is produced by the real filesystem tools, then files
are deleted by the real drivers, so the on-disk state matches what a user's
drive looks like after deletion. Images are stored in a sparse format
(*.afx: only non-zero sectors) together with manifest.tsv, which lists the
expected files, sizes and SHA-256 hashes the tests check against.

NEVER point this script at a real disk: it only works on image files it creates.
"""
import hashlib, io, os, random, shutil, struct, subprocess, sys, tempfile, zipfile, zlib

OUT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "engine", "tests", "fixtures"))
WORK = tempfile.mkdtemp(prefix="arshfix-")
MANIFEST = []
R = random.Random(20261220)

def sh(*cmd, **kw):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, **kw)

def sha(b): return hashlib.sha256(b).hexdigest()

def rand_bytes(n, r=R): return bytes(r.getrandbits(8) for _ in range(n))

# --------------------------------------------------------------------- samples
def make_samples():
    from PIL import Image, ImageDraw
    s = {}
    img = Image.new("RGB", (320, 240))
    d = ImageDraw.Draw(img)
    for y in range(240):
        d.line([(0, y), (319, y)], fill=(y, 255 - y, (y * 3) % 256))
    d.ellipse([60, 40, 260, 200], outline=(255, 255, 0), width=5)
    def pil(fmt, im=img, **kw):
        b = io.BytesIO(); im.save(b, fmt, **kw); return b.getvalue()
    s["jpg"] = pil("JPEG", quality=85)
    img2 = img.rotate(90, expand=True)
    s["jpg2"] = pil("JPEG", im=img2, quality=80, progressive=True)
    s["png"] = pil("PNG")
    s["gif"] = pil("GIF", im=img.convert("P"))
    s["bmp"] = pil("BMP", im=img.resize((120, 90)))
    s["tif"] = pil("TIFF", im=img.resize((160, 120)))
    s["pdf"] = make_pdf()
    s["doc"] = make_cfb("WordDocument", rand_bytes(8192))
    s["xls"] = make_cfb("Workbook", rand_bytes(4608))
    s["docx"] = make_ooxml("word")
    s["xlsx"] = make_ooxml("xl")
    s["pptx"] = make_ooxml("ppt")
    zb = io.BytesIO()
    with zipfile.ZipFile(zb, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("readme.txt", "ARSH zip sample\n" * 50)
        z.writestr("data/values.csv", "\n".join(f"{i},{i*i}" for i in range(300)))
    s["zip"] = zb.getvalue()
    s["txt"] = ("ARSH SSD RECOVERY PRO plain text sample.\r\n" + "The quick brown fox jumps over the lazy dog. " * 40 + "\r\n").encode()
    tmp = os.path.join(WORK, "arc"); os.makedirs(tmp, exist_ok=True)
    payload = os.path.join(tmp, "payload.bin")
    open(payload, "wb").write(rand_bytes(20000))
    sh("rar", "a", "-ma5", "-m3", "-idq", os.path.join(tmp, "a5.rar"), "payload.bin", cwd=tmp)
    s["rar"] = open(os.path.join(tmp, "a5.rar"), "rb").read()
    s["rar4"] = make_rar4("stored.txt", b"RAR4 stored file contents\n" * 40)
    sh("7z", "a", "-bd", os.path.join(tmp, "a.7z"), "payload.bin", cwd=tmp)
    s["7z"] = open(os.path.join(tmp, "a.7z"), "rb").read()
    def ff(args, ext):
        p = os.path.join(tmp, "media." + ext)
        if os.path.exists(p): os.remove(p)
        sh("ffmpeg", "-hide_banner", "-loglevel", "error", *args, "-fflags", "+bitexact", "-map_metadata", "-1", p)
        return open(p, "rb").read()
    vid = ["-f", "lavfi", "-i", "testsrc=size=64x48:rate=10", "-t", "1", "-pix_fmt", "yuv420p", "-c:v", "mpeg4"]
    s["mp4"] = ff(vid, "mp4")
    s["mov"] = ff(vid, "mov")
    s["avi"] = ff(vid, "avi")
    s["mkv"] = ff(vid, "mkv")
    s["mp3"] = ff(["-f", "lavfi", "-i", "sine=frequency=440:duration=1", "-c:a", "libmp3lame", "-b:a", "64k", "-id3v2_version", "3", "-write_xing", "0"], "mp3")
    s["wav"] = ff(["-f", "lavfi", "-i", "sine=frequency=440:duration=0.5", "-c:a", "pcm_s16le"], "wav")
    return s

def make_pdf():
    objs = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
            b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 4 0 R >>"]
    content = b"BT /F1 12 Tf 20 100 Td (ARSH PDF sample) Tj ET"
    objs.append(b"<< /Length %d >>\nstream\n" % len(content) + content + b"\nendstream")
    out = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offs = []
    for i, o in enumerate(objs, 1):
        offs.append(len(out)); out += b"%d 0 obj\n" % i + o + b"\nendobj\n"
    x = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
    for o in offs: out += b"%010d 00000 n \n" % o
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x)
    return bytes(out)

def make_cfb(stream, data):
    assert len(data) % 512 == 0 and len(data) >= 4096
    n = len(data) // 512
    hdr = bytearray(512)
    hdr[0:8] = bytes.fromhex("D0CF11E0A1B11AE1")
    struct.pack_into("<HHHHH", hdr, 24, 0x3E, 3, 0xFFFE, 9, 6)
    struct.pack_into("<IIIIIIIII", hdr, 40, 0, 1, 1, 0, 4096, 0xFFFFFFFE, 0, 0xFFFFFFFE, 0)
    for i in range(109): struct.pack_into("<I", hdr, 76 + 4 * i, 0 if i == 0 else 0xFFFFFFFF)
    fat = [0xFFFFFFFF] * 128
    fat[0] = 0xFFFFFFFD; fat[1] = 0xFFFFFFFE
    for i in range(n): fat[2 + i] = 3 + i if i < n - 1 else 0xFFFFFFFE
    fatsec = struct.pack("<128I", *fat)
    def dent(name, typ, child, start, size):
        e = bytearray(128)
        nm = (name + "\0").encode("utf-16-le") if name else b""
        e[0:len(nm)] = nm
        struct.pack_into("<HBB", e, 64, len(nm), typ, 1)
        struct.pack_into("<III", e, 68, 0xFFFFFFFF, 0xFFFFFFFF, child)
        struct.pack_into("<IQ", e, 116, start, size)
        return bytes(e)
    d = dent("Root Entry", 5, 1, 0xFFFFFFFE, 0) + dent(stream, 2, 0xFFFFFFFF, 2, len(data))
    d += dent("", 0, 0xFFFFFFFF, 0, 0) * 2
    return bytes(hdr) + fatsec + d + data

def make_ooxml(kind):
    b = io.BytesIO()
    main = {"word": "word/document.xml", "xl": "xl/workbook.xml", "ppt": "ppt/presentation.xml"}[kind]
    with zipfile.ZipFile(b, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("[Content_Types].xml", '<?xml version="1.0"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"/>')
        z.writestr("_rels/.rels", '<?xml version="1.0"?><Relationships/>')
        z.writestr(main, '<?xml version="1.0"?><root>' + "ARSH sample content " * 200 + "</root>")
    return b.getvalue()

def make_rar4(name, data):
    out = bytearray(b"Rar!\x1a\x07\x00")
    mh = bytearray(struct.pack("<HBHHHI", 0, 0x73, 0, 13, 0, 0))
    struct.pack_into("<H", mh, 0, zlib.crc32(mh[2:]) & 0xFFFF)
    out += mh
    nb = name.encode()
    fh = bytearray(struct.pack("<HBHH", 0, 0x74, 0x8000, 32 + len(nb)))
    fh += struct.pack("<IIBIIBBHI", len(data), len(data), 2, zlib.crc32(data), 0x5A8E3100, 29, 0x30, len(nb), 0x20) + nb
    struct.pack_into("<H", fh, 0, zlib.crc32(fh[2:]) & 0xFFFF)
    out += fh + data
    out += bytes.fromhex("C43D7B00400700")
    return bytes(out)

# --------------------------------------------------------------------- sparse format
def save_afx(path_img, name):
    data = open(path_img, "rb").read()
    out = bytearray(b"ARSHFIX1") + struct.pack("<QI", len(data), 512)
    runs = []
    i, n = 0, len(data) // 512
    zero = bytes(512)
    while i < n:
        if data[i*512:(i+1)*512] == zero: i += 1; continue
        j = i
        while j < n and data[j*512:(j+1)*512] != zero: j += 1
        runs.append((i, j - i)); i = j
    out += struct.pack("<Q", len(runs))
    for st, cnt in runs:
        out += struct.pack("<QI", st, cnt) + data[st*512:(st+cnt)*512]
    open(os.path.join(OUT, name), "wb").write(out)
    return data

def man(*fields): MANIFEST.append("\t".join(str(f) for f in fields))

# --------------------------------------------------------------------- filesystems
TREE = None
def file_tree(s):
    big = rand_bytes(300000)
    return {
        "Photos/Holiday Photo 2024.jpg": s["jpg"],
        "Photos/portrait.png": s["png"],
        "Docs/Quarterly report.pdf": s["pdf"],
        "Docs/Budget.xlsx": s["xlsx"],
        "Docs/Letter.docx": s["docx"],
        "notes.txt": b"short resident note: ARSH\n" * 12,
        "big.bin": big,
        "Archive/old/backup.zip": s["zip"],
        "Archive/old/legacy.doc": s["doc"],
        "Videos/clip.mp4": s["mp4"],
        "Music/tone.mp3": s["mp3"],
    }
DELETE_FILES = ["Photos/Holiday Photo 2024.jpg", "Docs/Quarterly report.pdf", "notes.txt", "Videos/clip.mp4", "big.bin"]
DELETE_DIRS = ["Archive"]

def deleted_set(tree):
    d = set(DELETE_FILES)
    for p in tree:
        if any(p.startswith(x + "/") for x in DELETE_DIRS): d.add(p)
    return d

def populate_mounted(root, tree):
    for p, b in tree.items():
        full = os.path.join(root, p)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "wb") as f: f.write(b)
    os.sync()

def delete_mounted(root):
    for p in DELETE_FILES: os.remove(os.path.join(root, p))
    for d in DELETE_DIRS: shutil.rmtree(os.path.join(root, d))
    os.sync()

def record_fs(fixture, tree):
    dels = deleted_set(tree)
    for p, b in tree.items():
        man(fixture, "file", "\\" + p.replace("/", "\\"), 1 if p in dels else 0, len(b), sha(b))

def build_ntfs(tree):
    img = os.path.join(WORK, "ntfs.img"); mnt = os.path.join(WORK, "mnt_ntfs"); os.makedirs(mnt)
    with open(img, "wb") as f: f.truncate(24 << 20)
    sh("mkntfs", "-F", "-Q", "-q", "-c", "4096", "-L", "ARSHNTFS", img)
    sh("ntfs-3g", img, mnt); populate_mounted(mnt, tree); sh("umount", mnt)
    sh("ntfs-3g", img, mnt); delete_mounted(mnt); sh("umount", mnt)
    save_afx(img, "ntfs.afx"); record_fs("ntfs.afx", tree)
    return img

def build_fat32(tree):
    img = os.path.join(WORK, "fat32.img")
    with open(img, "wb") as f: f.truncate(48 << 20)
    sh("mkfs.vfat", "-F", "32", "-s", "8", "-n", "ARSHFAT", img)
    env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
    dirs = sorted({os.path.dirname(p) for p in tree if os.path.dirname(p)})
    made = set()
    for d in dirs:
        parts = d.split("/")
        for i in range(1, len(parts) + 1):
            sub = "/".join(parts[:i])
            if sub not in made:
                sh("mmd", "-i", img, "::/" + sub, env=env); made.add(sub)
    for p, b in tree.items():
        src = os.path.join(WORK, "fatsrc.bin"); open(src, "wb").write(b)
        sh("mcopy", "-i", img, src, "::/" + p, env=env)
    for p in DELETE_FILES: sh("mdel", "-i", img, "::/" + p, env=env)
    for d in DELETE_DIRS: sh("mdeltree", "-i", img, "::/" + d, env=env)
    save_afx(img, "fat32.afx"); record_fs("fat32.afx", tree)
    return img

def build_exfat(tree):
    img = os.path.join(WORK, "exfat.img"); mnt = os.path.join(WORK, "mnt_exfat"); os.makedirs(mnt)
    with open(img, "wb") as f: f.truncate(16 << 20)
    sh("mkfs.exfat", "-c", "4096", "-L", "ARSHEXFAT", img)
    loop = subprocess.run(["losetup", "-f", "--show", img], check=True, capture_output=True, text=True).stdout.strip()
    try:
        sh("mount.exfat-fuse", loop, mnt); populate_mounted(mnt, tree); sh("umount", mnt)
        sh("mount.exfat-fuse", loop, mnt); delete_mounted(mnt); sh("umount", mnt)
    finally:
        sh("losetup", "-d", loop)
    save_afx(img, "exfat.afx"); record_fs("exfat.afx", tree)
    return img

def build_disks(fat_img, ntfs_img, exfat_img):
    # GPT disk: FAT32 at 1 MiB, exFAT after it.
    g = os.path.join(WORK, "gpt.img")
    with open(g, "wb") as f: f.truncate(70 << 20)
    sh("sgdisk", "-n", "1:2048:+48M", "-t", "1:0700", "-c", "1:Data", "-n", "2:0:+16M", "-t", "2:0700", "-c", "2:Media", g)
    out = subprocess.run(["sgdisk", "-i", "2", g], check=True, capture_output=True, text=True).stdout
    p2 = int([l for l in out.splitlines() if l.startswith("First sector")][0].split()[2])
    with open(g, "r+b") as f:
        f.seek(2048 * 512); f.write(open(fat_img, "rb").read())
        f.seek(p2 * 512); f.write(open(exfat_img, "rb").read())
    save_afx(g, "gpt_disk.afx")
    man("gpt_disk.afx", "partition", 1, 2048 * 512, 48 << 20, "FAT32", "Data")
    man("gpt_disk.afx", "partition", 2, p2 * 512, 16 << 20, "exFAT", "Media")
    # MBR disk with one NTFS partition.
    m = os.path.join(WORK, "mbr.img")
    with open(m, "wb") as f: f.truncate(26 << 20)
    subprocess.run(["sfdisk", "-q", m], input="label: dos\nstart=2048, size=%d, type=7\n" % ((24 << 20) // 512),
                   check=True, text=True, stdout=subprocess.DEVNULL)
    with open(m, "r+b") as f:
        f.seek(2048 * 512); f.write(open(ntfs_img, "rb").read())
    save_afx(m, "mbr_disk.afx")
    man("mbr_disk.afx", "partition", 1, 2048 * 512, 24 << 20, "NTFS", "")

# --------------------------------------------------------------------- carving image
def build_carve(s):
    img = bytearray()
    def pad_to(align=512):
        while len(img) % align: img.append(0)
    def gap():
        kind = R.randint(0, 2)
        if kind == 0: img.extend(bytes(512 * R.randint(1, 6)))
        elif kind == 1: img.extend(rand_bytes(512 * R.randint(1, 3)))
        else: img.extend(b"\x00" * 1024)
    order = ["jpg", "png", "gif", "bmp", "tif", "pdf", "doc", "xls", "docx", "xlsx", "pptx", "zip", "rar", "rar4", "7z",
             "mp4", "mov", "avi", "mkv", "mp3", "wav", "jpg2", "txt"]
    ext = {"rar4": "rar", "jpg2": "jpg", "tif": "tif"}
    img.extend(bytes(4096))
    for k in order:
        gap(); pad_to()
        off = len(img); data = s[k]
        img.extend(data)
        man("carve.afx", "carve", ext.get(k, k), off, len(data), sha(data), "ok")
        pad_to()
    # Duplicate of the PNG.
    gap(); pad_to(); off = len(img); img.extend(s["png"])
    man("carve.afx", "carve", "png", off, len(s["png"]), sha(s["png"]), "duplicate"); pad_to()
    # PNG with a corrupted IDAT byte -> CRC mismatch.
    bad = bytearray(s["png"]); idat = bad.find(b"IDAT"); bad[idat + 40] ^= 0xFF
    gap(); pad_to(); off = len(img); img.extend(bad)
    man("carve.afx", "carve", "png", off, len(bad), sha(bytes(bad)), "corrupt"); pad_to()
    # Fragmented JPEG: first half, then an unrelated GIF, then the second half.
    j = s["jpg2"]; half = (len(j) // 2) // 512 * 512
    gap(); pad_to(); off = len(img); img.extend(j[:half]); pad_to()
    img.extend(s["gif"]); pad_to(); img.extend(j[half:]); pad_to()
    man("carve.afx", "carve", "jpg", off, len(j), sha(j), "fragmented")
    img.extend(bytes(8192))
    p = os.path.join(WORK, "carve.img"); open(p, "wb").write(img)
    save_afx(p, "carve.afx")

def main():
    os.makedirs(OUT, exist_ok=True)
    s = make_samples()
    for k, v in s.items():
        open(os.path.join(OUT, "sample." + k), "wb").write(v)
        man("sample." + k, "sample", k, len(v), sha(v))
    tree = file_tree(s)
    n = build_ntfs(tree); f = build_fat32(tree); e = build_exfat(tree)
    build_disks(f, n, e)
    build_carve(s)
    open(os.path.join(OUT, "manifest.tsv"), "w").write("\n".join(MANIFEST) + "\n")
    shutil.rmtree(WORK, ignore_errors=True)
    print("fixtures written to", OUT)

if __name__ == "__main__":
    main()
