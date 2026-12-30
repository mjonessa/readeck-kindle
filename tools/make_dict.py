#!/usr/bin/env python3
"""Small StarDict dictionaries for the tests:  tools/make_dict.py <folder>"""
import gzip, os, struct, sys, zlib

out = sys.argv[1]
CHUNK = 300  # small pieces, so that entries cross them


def dictzip(data):
    parts = []
    for i in range(0, len(data), CHUNK):
        z = zlib.compressobj(9, zlib.DEFLATED, -15)
        parts.append(z.compress(data[i:i + CHUNK]) + z.flush(zlib.Z_FULL_FLUSH))
    ra = struct.pack("<HHH", 1, CHUNK, len(parts)) + b"".join(struct.pack("<H", len(p)) for p in parts)
    extra = b"RA" + struct.pack("<H", len(ra)) + ra
    return (b"\x1f\x8b\x08\x0c\0\0\0\0\0\x03" + struct.pack("<H", len(extra)) + extra + b"t.dict\0" + b"".join(parts)
            + b"\x03\0" + struct.pack("<II", zlib.crc32(data), len(data)))


def write(name, title, entries, seq=None, syn=(), dz=False, idxgz=False, bits=32):
    os.makedirs(f"{out}/{name}", exist_ok=True)
    base = f"{out}/{name}/{name}"
    idx = body = b""
    for word, data in entries:
        data = data if isinstance(data, bytes) else data.encode()
        idx += word.encode() + b"\0" + struct.pack(">Q" if bits == 64 else ">I", len(body)) + struct.pack(">I", len(data))
        body += data
    if idxgz:
        gzip.open(base + ".idx.gz", "wb").write(idx)
    else:
        open(base + ".idx", "wb").write(idx)
    open(base + (".dict.dz" if dz else ".dict"), "wb").write(dictzip(body) if dz else body)
    if syn:
        open(base + ".syn", "wb").write(b"".join(w.encode() + b"\0" + struct.pack(">I", i) for w, i in syn))
    with open(base + ".ifo", "w") as f:
        f.write(f"StarDict's dict ifo file\nversion=3.0.0\nbookname={title}\nwordcount={len(entries)}\nidxfilesize={len(idx)}\n")
        if bits == 64:
            f.write("idxoffsetbits=64\n")
        if seq:
            f.write(f"sametypesequence={seq}\n")


filler = [(f"a{i:04d}", "".join(f"filler {i} {i * j} " for j in range(i % 40))) for i in range(500)]
write("english", "Test English", sorted(filler + [
    ("harbour", "<b>har·bour</b> <i>noun</i><p>A place on the coast where ships shelter.</p><p>" + "Long entry. " * 80 + "The end.</p>"),
    ("lie", "<i>verb</i> To be flat."), ("run", "<i>verb</i> To go fast."), ("Table", "Furniture."), ("two", "One more than one."), ("table", "Rows & columns."),
], key=lambda e: e[0].lower()), seq="h", dz=True)
write("french", "Test français", [("été", "summer < autumn\nsecond line"), ("mot", "word")], seq="m", syn=[("mots", 1), ("étés", 0)], idxgz=True, bits=64)
write("mixed", "Mixed fields", [("run", b"tr\xca\x8cn\0mplain text\0" + b"W" + struct.pack(">I", 3) + b"abc" + b"x<k>run</k>\ncourse\0")])
