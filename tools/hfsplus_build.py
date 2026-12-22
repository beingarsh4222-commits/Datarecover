#!/usr/bin/env python3
"""
Builds the HFS+ test volume for the engine tests.

Why a builder: this Linux environment has no HFS+ kernel driver (and no Mac),
so files cannot be written by a real HFS+ implementation here. The volume is
therefore created by Apple's own mkfs.hfsplus (hfsprogs, diskdev_cmds), files
are added by writing catalog records, extents-overflow records, file data and
allocation-bitmap bits as described in Apple Technical Note TN1150, and the
final image must pass Apple's fsck.hfsplus (make_fixtures_phase5.py checks it).

Deletion is emulated the way the HFS+ B-tree code deletes a record: the record
is removed from its leaf node and the following records are moved down over
it. Only the old tail of the node remains past the new free-space offset, so
typically just thread records (name + parent, no data location) survive. The
engine therefore reports most deleted HFS+ files as METADATA ONLY, which is
also what happens on a real Mac without journal analysis.

Usage: hfsplus_build.py <image> <fixtures_dir>   (prints manifest rows)
NEVER point this at a real disk.
"""
import hashlib, os, random, struct, subprocess, sys

IMG, FIX = sys.argv[1], sys.argv[2]
R = random.Random(1904)
def sample(k): return open(os.path.join(FIX, "sample." + k), "rb").read()
def sha(b): return hashlib.sha256(b).hexdigest()

with open(IMG, "wb") as f: f.truncate(16 << 20)
subprocess.run(["mkfs.hfsplus", "-v", "ARSHHFS", IMG], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
d = bytearray(open(IMG, "rb").read())
VH = 1024
bs, total_blocks = struct.unpack_from(">II", d, VH + 0x28)

def fork(off):
    ls, clump, tb = struct.unpack_from(">QII", d, VH + off)
    ext = [struct.unpack_from(">II", d, VH + off + 16 + 8 * i) for i in range(8)]
    return ls, [e for e in ext if e[1]]

_, alloc_ext = fork(0x70)
_, ext_ext = fork(0xC0)
_, cat_ext = fork(0x110)
alloc_off = alloc_ext[0][0] * bs
cat_off = cat_ext[0][0] * bs
ext_off = ext_ext[0][0] * bs

def bit(b, on):
    byte = alloc_off + b // 8
    m = 0x80 >> (b % 8)
    d[byte] = (d[byte] | m) if on else (d[byte] & ~m)

def used(b): return d[alloc_off + b // 8] & (0x80 >> (b % 8))

# ---------------------------------------------------------------- data allocation
cursor = 600  # well after the metadata files

def allocate(nblocks, gap=0):
    global cursor
    start = cursor
    for b in range(start, start + nblocks):
        assert not used(b)
        bit(b, True)
    cursor = start + nblocks + gap
    return start

def write_extents(data, pieces=1):
    n = (len(data) + bs - 1) // bs
    exts, done = [], 0
    per = [n // pieces + (1 if i < n % pieces else 0) for i in range(pieces)]
    for k in per:
        if k == 0: continue
        s = allocate(k, gap=1 if pieces > 1 else 0)  # gaps make the file fragmented
        chunk = data[done * bs:(done + k) * bs]
        d[s * bs:s * bs + len(chunk)] = chunk
        exts.append((s, k)); done += k
    return exts

# ---------------------------------------------------------------- records
HFS_DATE = 0xE74EA1E0
CNID = [16]
def cnid():
    v = CNID[0]; CNID[0] += 1; return v

def key(parent, name):
    u = name.encode("utf-16-be")
    return struct.pack(">HIH", 6 + len(u), parent, len(u) // 2) + u

def perms(mode): return struct.pack(">IIBBHI", 0, 0, 0, 0, mode, 0)

def forkdata(size, exts):
    # totalBlocks counts every extent of the fork, including those in the overflow file.
    b = struct.pack(">QII", size, 0, sum(e[1] for e in exts))
    for i in range(8):  # only the first 8 extents live in the catalog record
        b += struct.pack(">II", *exts[i]) if i < len(exts) else bytes(8)
    return b

def folder_rec(fid, valence):
    return (struct.pack(">HHII", 1, 0, valence, fid) + struct.pack(">IIIII", HFS_DATE, HFS_DATE, HFS_DATE, HFS_DATE, 0)
            + perms(0o040755) + bytes(16) + bytes(16) + struct.pack(">II", 0, 0))

def file_rec(fid, size, exts):
    return (struct.pack(">HHII", 2, 0x0002, 0, fid) + struct.pack(">IIIII", HFS_DATE, HFS_DATE, HFS_DATE, HFS_DATE, 0)
            + perms(0o100644) + bytes(16) + bytes(16) + struct.pack(">II", 0, 0) + forkdata(size, exts) + forkdata(0, []))

def thread_rec(kind, parent, name):
    u = name.encode("utf-16-be")
    return struct.pack(">HHIH", kind, 0, parent, len(u) // 2) + u

def fold(name): return name.lower()

# ---------------------------------------------------------------- tree
folders = {"": 2}                 # path -> CNID (2 = root)
parent_of = {2: 1}
files = {}                        # path -> (cnid, size, exts, data)

def mkdir(path):
    if path in folders: return folders[path]
    parent = path.rsplit("/", 1)[0] if "/" in path else ""
    p = mkdir(parent) if parent else 2
    folders[path] = cnid(); parent_of[folders[path]] = p
    return folders[path]

content = {
    "Photos/Holiday Photo 2024.jpg": (sample("jpg"), 1),
    "Photos/portrait.png": (sample("png"), 1),
    "Docs/Quarterly report.pdf": (sample("pdf"), 1),
    "Docs/Letter.docx": (sample("docx"), 1),
    "Docs/Budget.xlsx": (sample("xlsx"), 1),
    "notes.txt": (b"HFS+ notes file\n" * 30, 1),
    "big.bin": (bytes(R.getrandbits(8) for _ in range(300000)), 1),
    "frag.bin": (bytes(R.getrandbits(8) for _ in range(160000)), 10),   # 10 extents: 2 go to the overflow file
    "Archive/old/backup.zip": (sample("zip"), 1),
}
deleted = {"Photos/Holiday Photo 2024.jpg", "Docs/Quarterly report.pdf", "big.bin", "Archive/old/backup.zip"}
deleted_dirs = {"Archive", "Archive/old"}

for path, (data, pieces) in content.items():
    parent = path.rsplit("/", 1)[0] if "/" in path else ""
    pid = mkdir(parent) if parent else 2
    exts = write_extents(data, pieces)
    files[path] = (cnid(), len(data), exts, data, pid)

def records(include_deleted):
    recs = []
    vol_name = "ARSHHFS"
    live_dirs = {p for p in folders if p and (include_deleted or p not in deleted_dirs)}
    live_files = {p for p in files if include_deleted or p not in deleted}
    def children(pid):
        return sum(1 for p in live_dirs if parent_of[folders[p]] == pid) + sum(1 for p in live_files if files[p][4] == pid)
    recs.append((key(1, vol_name), folder_rec(2, children(2))))
    recs.append((key(2, ""), thread_rec(3, 1, vol_name)))
    for p in live_dirs:
        fid, name = folders[p], p.rsplit("/", 1)[-1]
        recs.append((key(parent_of[fid], name), folder_rec(fid, children(fid))))
        recs.append((key(fid, ""), thread_rec(3, parent_of[fid], name)))
    for p in live_files:
        fid, size, exts, _, pid = files[p]
        name = p.rsplit("/", 1)[-1]
        recs.append((key(pid, name), file_rec(fid, size, exts)))
        recs.append((key(fid, ""), thread_rec(4, pid, name)))
    def sortkey(r):
        k = r[0]
        pid = struct.unpack_from(">I", k, 2)[0]
        name = k[8:].decode("utf-16-be")
        return (pid, fold(name))
    recs.sort(key=sortkey)
    return recs, len(live_files), len(live_dirs)

NS = 4096
def write_leaf(node_index, recs, base, old=None):
    off = base + node_index * NS
    node = bytearray(old) if old is not None else bytearray(NS)
    data = b"".join(k + r for k, r in recs)
    assert 14 + len(data) + 2 * (len(recs) + 1) <= NS, "records do not fit one node"
    node[0:14] = struct.pack(">IIbBHH", 0, 0, -1, 1, len(recs), 0)
    node[14:14 + len(data)] = data            # bytes past the new end keep the old (deleted) records
    pos = 14
    offs = []
    for k, r in recs:
        offs.append(pos); pos += len(k) + len(r)
    offs.append(pos)
    tail = NS - 2 * len(offs)
    # Old offset-table slots that are no longer used: cleared, as the B-tree code rewrites the table.
    node[14 + len(data):NS] = node[14 + len(data):NS] if old is not None else bytes(NS - 14 - len(data))
    for i, o in enumerate(offs): struct.pack_into(">H", node, NS - 2 * (i + 1), o)
    for i in range(len(offs), (NS - pos) // 2):
        p2 = NS - 2 * (i + 1)
        if p2 < pos: break
        if old is None: struct.pack_into(">H", node, p2, 0)
    d[off:off + NS] = node
    return bytes(node)

def set_header(base, leaf_records, depth, root, first, last, free_delta=0):
    h = base + 14
    struct.pack_into(">HIIII", d, h, depth, root, leaf_records, first, last)
    if free_delta:
        free = struct.unpack_from(">I", d, h + 26)[0]
        struct.pack_into(">I", d, h + 26, free - free_delta)

# Extents overflow: frag.bin's extents 9 and 10 (key: keyLength=10, forkType 0, pad, fileID, startBlock).
fid, size, exts, _, _ = files["frag.bin"]
if len(exts) > 8:
    rest = exts[8:]
    start_block = sum(e[1] for e in exts[:8])
    k = struct.pack(">HBBII", 10, 0, 0, fid, start_block)
    r = b"".join(struct.pack(">II", *e) for e in rest) + bytes(8 * (8 - len(rest)))
    write_leaf(1, [(k, r)], ext_off)
    set_header(ext_off, 1, 1, 1, 1, 1, free_delta=1)
    d[ext_off + 248] |= 0x40  # node 1 in the header node's map record (node 0 already marked)

# State 1: everything present (one leaf node).
recs, nf, nd = records(True)
first_node = write_leaf(1, recs, cat_off)
# State 2: deletions. The deleted records are removed and the following
# records move down over them; only the old tail of the node stays behind in
# its free space. (Apple's fsck_hfs requires *released* nodes to be erased, so
# a real Mac leaves deleted records only in such slack, if at all.)
recs, nf, nd = records(False)
write_leaf(1, recs, cat_off, old=first_node)
set_header(cat_off, len(recs), 1, 1, 1, 1)
for p in deleted:
    for s, n in files[p][2]:
        for b in range(s, s + n): bit(b, False)

free = sum(1 for b in range(total_blocks) if not used(b))
struct.pack_into(">II", d, VH + 0x20, nf, nd)          # fileCount, folderCount
struct.pack_into(">I", d, VH + 0x30, free)              # freeBlocks
struct.pack_into(">I", d, VH + 0x40, CNID[0])           # nextCatalogID
struct.pack_into(">I", d, VH + 0x34, cursor)            # nextAllocation
d[len(d) - 1024:len(d) - 512] = d[VH:VH + 512]          # alternate volume header
open(IMG, "wb").write(d)

for p, (cid, size, exts, data, _) in files.items():
    print("\t".join(["file", "\\" + p.replace("/", "\\"), "1" if p in deleted else "0", str(size), sha(data)]))
