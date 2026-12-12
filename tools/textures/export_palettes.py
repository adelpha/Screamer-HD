"""Write each track's palette (MAPn.COL in GFX\\MAPnH.DAT / MAPnL.DAT) as a GIMP palette (.gpl).

    py -3.14 tools/textures/export_palettes.py [--data SCREAMER] [--out palettes]

The palettes are 6-bit VGA values; they are scaled to 8 bits as the game's are shown
(v << 2 | v >> 4, as palette_from_vga does). Each colour is named by its index.
Archive format: src/core/archive.h.
"""

import argparse
import glob
import os
import struct


def lzw_decode(data, size):
    out = bytearray()
    bits = acc = pos = 0
    width = 9
    table = [bytes([i]) for i in range(256)] + [b"", b""]
    prev = None
    while len(out) < size:
        while bits < width:
            if pos >= len(data):
                return bytes(out)
            acc |= data[pos] << bits
            pos += 1
            bits += 8
        code = acc & ((1 << width) - 1)
        acc >>= width
        bits -= width
        if code == 0x100:
            table = table[:0x102]
            width = 9
            prev = None
            continue
        if code == 0x101:
            break
        if code < len(table):
            entry = table[code]
            if prev is not None:
                table.append(prev + entry[:1])
        else:
            entry = prev + prev[:1]
            table.append(entry)
        out += entry
        prev = entry
        if len(table) >= (1 << width) and width < 12:
            width += 1
    return bytes(out[:size])


def read_entry(path, want):
    data = open(path, "rb").read()
    dsize = struct.unpack_from("<I", data, len(data) - 4)[0]
    d = len(data) - 4 - dsize
    for e in range(d, len(data) - 4, 32):
        raw = bytes(b ^ 0x3A for b in data[e:e + 16])
        name = raw.split(b"\0")[0].decode("latin-1")
        if not name:
            break
        off, packed, size, flags = struct.unpack_from("<4I", data, e + 16)
        if name.upper() == want.upper():
            blob = data[off:off + packed]
            return lzw_decode(blob, size) if flags & 2 else blob
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", default="SCREAMER")
    ap.add_argument("--out", default="palettes")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    seen = {}
    for dat in sorted(glob.glob(os.path.join(args.data, "GFX", "MAP*.DAT"))):
        base = os.path.splitext(os.path.basename(dat))[0]  # MAP1H
        track = base[:-1]
        col = read_entry(dat, track + ".COL")
        if not col or len(col) < 768:
            print(f"{dat}: no {track}.COL")
            continue
        rgb = [((v & 63) << 2) | ((v & 63) >> 4) for v in col[:768]]
        name = f"Screamer {track}" + (" (low detail)" if base.endswith("L") else "")
        lines = ["GIMP Palette", f"Name: {name}", "Columns: 16", "#"]
        for i in range(256):
            r, g, b = rgb[i * 3:i * 3 + 3]
            lines.append(f"{r:3d} {g:3d} {b:3d}\t{i}")
        text = "\n".join(lines) + "\n"
        same = seen.get(bytes(col[:768]))
        if same:
            print(f"{base}: same colours as {same}")
            continue
        out = os.path.join(args.out, f"{track if base.endswith('H') else base}.gpl")
        open(out, "w", newline="\n").write(text.replace(" (low detail)", "") if base.endswith("H") else text)
        seen[bytes(col[:768])] = base
        print(f"wrote {out}")


if __name__ == "__main__":
    main()
