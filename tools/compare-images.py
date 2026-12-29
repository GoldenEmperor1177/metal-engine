#!/usr/bin/env python3
"""Compare the pictures the samples draw with the saved reference pictures.

Usage: compare-images.py REFERENCE_DIR NEW_DIR [--update] [--only-present] [--skip NAME]...

Every REFERENCE_DIR/NAME.png must have a NEW_DIR/NAME.png of the same size. A pixel counts as
different when one of its channels differs by more than TOLERANCE; a picture fails when more than
MAX_DIFFERENT_PIXELS of its pixels differ. The tolerance lets two different Apple GPUs round a
little differently without hiding real mistakes. With --update the new pictures replace the
references. A picture named by --skip (NAME without .png) is left out: its sample said that this GPU
lacks what it needs and drew nothing. Reads 8-bit PNGs with the standard library only.
"""
import os
import shutil
import struct
import sys
import zlib

TOLERANCE = 3
MAX_DIFFERENT_PIXELS = 0.001  # fraction of the picture


def read_png(path):
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG file")
    pos = 8
    width = height = depth = color = None
    idat = []
    while pos + 8 <= len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            width, height, depth, color, _, _, interlace = struct.unpack(">IIBBBBB", body)
            if depth != 8 or interlace != 0 or color not in (0, 2, 4, 6):
                raise ValueError("only 8-bit pictures without interlacing are supported")
        elif kind == b"IDAT":
            idat.append(body)
        elif kind == b"IEND":
            break
    if width is None or not idat:
        raise ValueError("damaged PNG file")
    channels = {0: 1, 2: 3, 4: 2, 6: 4}[color]
    stride = width * channels
    raw = zlib.decompress(b"".join(idat))
    if len(raw) != (stride + 1) * height:
        raise ValueError("damaged PNG data")
    rows = []
    prev = bytearray(stride)
    for y in range(height):
        base = y * (stride + 1)
        filt = raw[base]
        line = bytearray(raw[base + 1:base + 1 + stride])
        if filt == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 255
        elif filt == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 255
        elif filt == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 255
        elif filt == 4:
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                b = prev[i]
                c = prev[i - channels] if i >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[i] = (line[i] + pred) & 255
        elif filt != 0:
            raise ValueError("damaged PNG data")
        rows.append(line)
        prev = line
    return width, height, channels, rows


def compare(reference, new):
    rw, rh, rc, rrows = read_png(reference)
    nw, nh, nc, nrows = read_png(new)
    if (rw, rh, rc) != (nw, nh, nc):
        return "size or format differs: %dx%dx%d against %dx%dx%d" % (rw, rh, rc, nw, nh, nc)
    different = 0
    worst = 0
    for a, b in zip(rrows, nrows):
        if a == b:
            continue
        for i in range(0, len(a), rc):
            d = max(abs(a[i + k] - b[i + k]) for k in range(rc))
            if d > TOLERANCE:
                different += 1
            worst = max(worst, d)
    share = different / float(rw * rh)
    if share > MAX_DIFFERENT_PIXELS:
        return "%d pixels (%.3f%%) differ, largest channel difference %d" % (different, share * 100, worst)
    return None


def main():
    argv = sys.argv[1:]
    skipped = set()
    while "--skip" in argv:
        at = argv.index("--skip")
        if at + 1 >= len(argv):
            print(__doc__)
            return 2
        skipped.add(argv[at + 1] + ".png")
        del argv[at:at + 2]
    args = [a for a in argv if a not in ("--update", "--only-present")]
    update = "--update" in argv
    only_present = "--only-present" in argv
    if len(args) != 2:
        print(__doc__)
        return 2
    reference_dir, new_dir = args
    if update:
        os.makedirs(reference_dir, exist_ok=True)
        names = sorted(n for n in os.listdir(new_dir) if n.endswith(".png"))
        for name in names:
            shutil.copyfile(os.path.join(new_dir, name), os.path.join(reference_dir, name))
        print("%d reference pictures updated" % len(names))
        return 0
    names = sorted(n for n in os.listdir(reference_dir) if n.endswith(".png"))
    names = [n for n in names if n not in skipped]
    if only_present:
        # For a folder that holds only some of the pictures: compare those, ask for no others.
        names = [n for n in names if os.path.exists(os.path.join(new_dir, n))]
    failed = 0
    for name in names:
        new = os.path.join(new_dir, name)
        if not os.path.exists(new):
            print("FAIL %s: the sample did not draw it" % name)
            failed += 1
            continue
        try:
            problem = compare(os.path.join(reference_dir, name), new)
        except (ValueError, zlib.error, OSError) as error:
            problem = str(error)
        if problem:
            print("FAIL %s: %s" % (name, problem))
            failed += 1
    extra = sorted(n for n in os.listdir(new_dir) if n.endswith(".png") and n not in names)
    for name in extra:
        print("NOTE %s has no reference picture yet" % name)
    print("%d pictures compared, %d differ" % (len(names), failed))
    return 1 if failed or not names else 0


if __name__ == "__main__":
    sys.exit(main())
