"""ngage-png2mbm: build a Symbian multi-bitmap file (.mbm) from PNG images.

    ngage-png2mbm -o app.mbm icon42x29.png icon44x44.png
    ngage-png2mbm -o app.mbm --fit 42x29,44x44 icon.png

Every PNG becomes a 24-bit colour bitmap followed by an 8-bit mask made from
its alpha channel, in command-line order.  That is the layout bmconv produces
for ``bmconv app.mbm /c24icon.bmp /c8icon_mask.bmp`` and the one genaif
expects for application icons; for the kagekero icons the output is
byte-identical to bmconv's.

The mask is black (0) where a pixel is visible and white (255) where it is
transparent.  Colour under transparent pixels is set to white, as in the
usual hand-made BMP pairs (it also compresses better).

Pure Python, standard library only.
"""
import os
import struct
import sys
import zlib

KWriteOnceFileStoreUid = 0x10000037
KMultiBitmapFileImageUid = 0x10000042
KMultiBitmapFileImageChecksum = 0x47396439

ENoBitmapCompression = 0
EByteRLECompression = 1
ETwentyFourBitRLECompression = 4

EColorBitmap = 1
SEPOC_BITMAP_HEADER_SIZE = 40


class Png2MbmError(Exception):
    pass


# --------------------------------------------------------------------------- PNG decoding

def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def _unfilter(data, pos, width, height, bpp_bytes, row_bytes):
    """Undo the PNG row filters of one (sub)image; returns (rows, new pos)."""
    rows = []
    prev = bytearray(row_bytes)
    for _ in range(height):
        if pos + 1 + row_bytes > len(data):
            raise Png2MbmError("truncated image data")
        ftype = data[pos]
        cur = bytearray(data[pos + 1:pos + 1 + row_bytes])
        pos += 1 + row_bytes
        if ftype == 1:
            for i in range(bpp_bytes, row_bytes):
                cur[i] = (cur[i] + cur[i - bpp_bytes]) & 0xff
        elif ftype == 2:
            for i in range(row_bytes):
                cur[i] = (cur[i] + prev[i]) & 0xff
        elif ftype == 3:
            for i in range(row_bytes):
                left = cur[i - bpp_bytes] if i >= bpp_bytes else 0
                cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 0xff
        elif ftype == 4:
            for i in range(row_bytes):
                left = cur[i - bpp_bytes] if i >= bpp_bytes else 0
                upleft = prev[i - bpp_bytes] if i >= bpp_bytes else 0
                cur[i] = (cur[i] + _paeth(left, prev[i], upleft)) & 0xff
        elif ftype != 0:
            raise Png2MbmError("bad filter type %d" % ftype)
        rows.append(cur)
        prev = cur
    return rows, pos


def _samples(row, width, channels, depth):
    """Unpack one filtered-out row into a list of sample values (0..255)."""
    n = width * channels
    if depth == 8:
        return list(row[:n])
    if depth == 16:
        return [row[2 * i] for i in range(n)]  # high byte
    out = []
    mask = (1 << depth) - 1
    per_byte = 8 // depth
    for i in range(n):
        byte = row[i // per_byte]
        shift = 8 - depth * (i % per_byte + 1)
        out.append((byte >> shift) & mask)
    return out


def read_png(path):
    """Decode a PNG file to (width, height, rgba rows), each row a list of (r, g, b, a)."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise Png2MbmError("%s: not a PNG file" % path)
    pos = 8
    ihdr = None
    palette = None
    trns = None
    idat = []
    while pos + 8 <= len(data):
        length, ctype = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            ihdr = struct.unpack(">IIBBBBB", body)
        elif ctype == b"PLTE":
            palette = [tuple(body[i:i + 3]) for i in range(0, len(body) - 2, 3)]
        elif ctype == b"tRNS":
            trns = body
        elif ctype == b"IDAT":
            idat.append(body)
        elif ctype == b"IEND":
            break
    if ihdr is None:
        raise Png2MbmError("%s: missing IHDR" % path)
    width, height, depth, color_type, _comp, _filt, interlace = ihdr
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color_type)
    if channels is None or depth not in (1, 2, 4, 8, 16):
        raise Png2MbmError("%s: unsupported PNG format (colour type %d, depth %d)" % (path, color_type, depth))
    if color_type == 3 and palette is None:
        raise Png2MbmError("%s: paletted PNG without PLTE" % path)
    try:
        raw = zlib.decompress(b"".join(idat))
    except zlib.error as e:
        raise Png2MbmError("%s: %s" % (path, e))

    bits = depth * channels
    bpp_bytes = max(1, bits // 8)

    # transparent colour key / palette alpha
    key = None
    pal_alpha = None
    if trns is not None:
        if color_type == 0 and len(trns) >= 2:
            key = (struct.unpack(">H", trns[:2])[0],)
        elif color_type == 2 and len(trns) >= 6:
            key = struct.unpack(">HHH", trns[:6])
        elif color_type == 3:
            pal_alpha = list(trns)

    def to_rgba(samples, w, rawrow):
        px = []
        maxv = (1 << depth) - 1
        for x in range(w):
            if color_type == 3:
                idx = samples[x]
                if idx >= len(palette):
                    raise Png2MbmError("%s: palette index out of range" % path)
                r, g, b = palette[idx]
                a = pal_alpha[idx] if pal_alpha is not None and idx < len(pal_alpha) else 255
            else:
                s = samples[x * channels:(x + 1) * channels]
                if depth < 8:
                    s = [v * 255 // maxv for v in s]
                if color_type == 0:
                    r = g = b = s[0]
                    a = 255
                elif color_type == 4:
                    r = g = b = s[0]
                    a = s[1]
                elif color_type == 2:
                    r, g, b = s
                    a = 255
                else:
                    r, g, b, a = s
                if key is not None:
                    # the key compares full-precision samples
                    if depth == 16:
                        full = tuple(struct.unpack(">H", rawrow[2 * (x * channels + c):2 * (x * channels + c) + 2])[0]
                                     for c in range(len(key)))
                    else:
                        full = tuple(samples[x * channels + c] for c in range(len(key)))
                    if full == key:
                        a = 0
            px.append((r, g, b, a))
        return px

    image = [[None] * width for _ in range(height)]
    if interlace == 0:
        passes = [(0, 0, 1, 1)]
    elif interlace == 1:
        passes = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]
    else:
        raise Png2MbmError("%s: unknown interlace method %d" % (path, interlace))
    pos = 0
    for x0, y0, dx, dy in passes:
        pw = (width - x0 + dx - 1) // dx if width > x0 else 0
        ph = (height - y0 + dy - 1) // dy if height > y0 else 0
        if pw == 0 or ph == 0:
            continue
        row_bytes = (pw * bits + 7) // 8
        rows, pos = _unfilter(raw, pos, pw, ph, bpp_bytes, row_bytes)
        for j, row in enumerate(rows):
            px = to_rgba(_samples(row, pw, channels, depth), pw, row)
            y = y0 + j * dy
            for i in range(pw):
                image[y][x0 + i * dx] = px[i]
    return width, height, image


# --------------------------------------------------------------------------- image operations

def parse_size(text):
    try:
        w, h = text.lower().split("x")
        w, h = int(w), int(h)
    except ValueError:
        raise Png2MbmError("bad size '%s' (expected WxH)" % text)
    if w <= 0 or h <= 0:
        raise Png2MbmError("bad size '%s'" % text)
    return w, h


def _scale_area(width, height, image, nw, nh):
    """Downscale by area averaging with premultiplied alpha."""
    out = []
    sx = width / float(nw)
    sy = height / float(nh)
    for j in range(nh):
        y0, y1 = j * sy, (j + 1) * sy
        row = []
        for i in range(nw):
            x0, x1 = i * sx, (i + 1) * sx
            acc = [0.0, 0.0, 0.0, 0.0]
            total = 0.0
            y = int(y0)
            while y < y1 and y < height:
                wy = min(y + 1, y1) - max(y, y0)
                x = int(x0)
                while x < x1 and x < width:
                    wgt = wy * (min(x + 1, x1) - max(x, x0))
                    r, g, b, a = image[y][x]
                    acc[0] += r * a * wgt
                    acc[1] += g * a * wgt
                    acc[2] += b * a * wgt
                    acc[3] += a * wgt
                    total += wgt
                    x += 1
                y += 1
            if acc[3] > 0:
                px = (int(round(acc[0] / acc[3])), int(round(acc[1] / acc[3])), int(round(acc[2] / acc[3])),
                      int(round(acc[3] / total)))
            else:
                px = (0, 0, 0, 0)
            row.append(px)
        out.append(row)
    return out


def fit(width, height, image, bw, bh):
    """Scale down (never up) to fit bw x bh, keeping the aspect ratio, and centre on a transparent canvas."""
    if width > bw or height > bh:
        scale = min(bw / float(width), bh / float(height))
        nw = max(1, int(round(width * scale)))
        nh = max(1, int(round(height * scale)))
        image = _scale_area(width, height, image, nw, nh)
        width, height = nw, nh
    canvas = [[(0, 0, 0, 0)] * bw for _ in range(bh)]
    ox = (bw - width) // 2
    oy = (bh - height) // 2
    for y in range(height):
        canvas[oy + y][ox:ox + width] = image[y]
    return bw, bh, canvas


# --------------------------------------------------------------------------- RLE compression (as bmconv)

def _write_byte_values(out, value, n):
    while n > 128:
        out += bytes((0x7f, value))
        n -= 128
    out += bytes((n - 1, value))


def _write_byte_data(out, data):
    n = len(data)
    i = 0
    while n > 128:
        out.append(0x80)
        out += data[i:i + 128]
        i += 128
        n -= 128
    out.append((256 - n) & 0xff)
    out += data[i:i + n]


def compress_byte_data(buf):
    """EByteRLECompression; returns None when bmconv would store the bitmap uncompressed."""
    size = len(buf)
    limit = size - max(size >> 6, 4)
    cutoff = (size >> 1) + (size >> 2)
    out = bytearray()
    p = 0

    def at(k):
        return buf[k] if k < size else None

    while p < limit:
        v = buf[p]
        if at(p + 1) == v and at(p + 2) == v:
            start = p
            p += 3
            while p < limit and buf[p] == v:
                p += 1
            _write_byte_values(out, v, p - start)
        else:
            start = p
            while p < limit and (at(p + 1) != v or at(p + 2) != v):
                p += 1
                v = buf[p]
            _write_byte_data(out, buf[start:p])
        if len(out) > cutoff:
            return None
    rest = size - p
    if rest > 0:
        if len(out) + rest > cutoff:
            return None
        _write_byte_data(out, buf[p:])
    return bytes(out)


def _write_24bit_values(out, pixel, n):
    while n > 128:
        out.append(0x7f)
        out += pixel
        n -= 128
    out.append(n - 1)
    out += pixel


def _write_24bit_data(out, data):
    n = len(data) // 3
    i = 0
    while n > 128:
        out.append(0x80)
        out += data[i:i + 384]
        i += 384
        n -= 128
    out.append((256 - n) & 0xff)
    out += data[i:i + 3 * n]


def compress_24bit_data(buf):
    """ETwentyFourBitRLECompression; returns None when bmconv would store the bitmap uncompressed.

    The literal scan reproduces bmconv's first-step look-ahead (it compares
    the fourth pixel with the second), so the output matches bmconv's."""
    size = len(buf)
    last = size - 3
    limit = (size * 7) // 8
    out = bytearray()
    s = 0
    while s < last:
        start = s
        pixel = buf[s:s + 3]
        s += 3
        if buf[s:s + 3] == pixel:
            s += 3
            while s < size and buf[s:s + 3] == pixel:
                s += 3
            _write_24bit_values(out, pixel, (s - start) // 3)
        else:
            pixel = buf[s:s + 3]
            s += 3
            while s < last and buf[s + 3:s + 6] != pixel:
                s += 3
                pixel = buf[s:s + 3]
            _write_24bit_data(out, buf[start:s])
        if len(out) > limit:
            return None
    if s < size:
        _write_24bit_data(out, buf[s:])
    if len(out) > limit:
        return None
    return bytes(out)


def decompress(data, unit, size):
    """Inverse of the compressors above (unit 1 or 3 bytes); used by the tests."""
    out = bytearray()
    i = 0
    while i < len(data) and len(out) < size:
        c = data[i]
        i += 1
        if c < 128:
            out += data[i:i + unit] * (c + 1)
            i += unit
        else:
            n = 256 - c
            out += data[i:i + n * unit]
            i += n * unit
    return bytes(out)


# --------------------------------------------------------------------------- bitmap encoding

def scanline_bytes(width, bpp):
    if bpp == 24:
        return (width * 3 + 11) // 12 * 12  # Symbian pads EColor16M lines to whole words of pixels
    return (width * bpp + 31) // 32 * 4


def color_bitmap(width, height, image, threshold):
    """24 bpp pixel data, top-down, BGR, padding bytes 0xff."""
    stride = scanline_bytes(width, 24)
    buf = bytearray(b"\xff" * (stride * height))
    for y, row in enumerate(image):
        o = y * stride
        for r, g, b, a in row:
            if a >= threshold:
                buf[o:o + 3] = bytes((b, g, r))
            o += 3
    return bytes(buf)


def mask_bitmap(width, height, image, threshold):
    """8 bpp mask (EColor256 indices): 0 = visible, 255 = transparent."""
    stride = scanline_bytes(width, 8)
    buf = bytearray(b"\xff" * (stride * height))
    for y, row in enumerate(image):
        o = y * stride
        for x, px in enumerate(row):
            if px[3] >= threshold:
                buf[o + x] = 0
    return bytes(buf)


def encode_bitmap(width, height, bpp, pixels, compress=True):
    """SEpocBitmapHeader followed by the (compressed) pixel data."""
    comp = ENoBitmapCompression
    data = pixels
    if compress:
        packed = compress_24bit_data(pixels) if bpp == 24 else compress_byte_data(pixels)
        if packed is not None:
            data = packed
            comp = ETwentyFourBitRLECompression if bpp == 24 else EByteRLECompression
    # bmconv derives the size in twips from the BMP resolution; for the usual
    # 72 dpi (2834 pixels/metre) sources it writes 2 twips per pixel.
    header = struct.pack("<10i", SEPOC_BITMAP_HEADER_SIZE + len(data), SEPOC_BITMAP_HEADER_SIZE,
                         width, height, width * 2, height * 2, bpp, EColorBitmap, 0, comp)
    return header + data


def build_mbm(bitmaps):
    """Multi-bitmap file: 20-byte header, the bitmaps, then the offset table."""
    body = bytearray()
    offsets = []
    for bm in bitmaps:
        offsets.append(20 + len(body))
        body += bm
    head = struct.pack("<5I", KWriteOnceFileStoreUid, KMultiBitmapFileImageUid, 0,
                       KMultiBitmapFileImageChecksum, 20 + len(body))
    trailer = struct.pack("<I", len(bitmaps)) + b"".join(struct.pack("<I", o) for o in offsets)
    return head + bytes(body) + trailer


def convert(inputs, sizes=None, mask=True, threshold=128, compress=True, verbose=False):
    bitmaps = []
    for path in inputs:
        width, height, image = read_png(path)
        variants = [fit(width, height, image, w, h) for w, h in sizes] if sizes else [(width, height, image)]
        for w, h, img in variants:
            if verbose:
                print("%s: %dx%d%s" % (path, w, h, " + mask" if mask else ""))
            bitmaps.append(encode_bitmap(w, h, 24, color_bitmap(w, h, img, threshold if mask else 0), compress))
            if mask:
                bitmaps.append(encode_bitmap(w, h, 8, mask_bitmap(w, h, img, threshold), compress))
    return build_mbm(bitmaps)


def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser(
        prog="ngage-png2mbm",
        description="Convert PNG images (with alpha) to a Symbian multi-bitmap file (.mbm). "
                    "Each PNG becomes a 24-bit colour bitmap plus an 8-bit mask, in the order given.",
        epilog="For application icons pass one PNG per icon size, e.g. icon42x29.png icon44x44.png. "
               "--fit derives several sizes from one PNG; scaling softens pixel art, so drawing each size "
               "separately gives better results.")
    ap.add_argument("inputs", nargs="+", metavar="PNG")
    ap.add_argument("-o", "--output", help="output .mbm (default: first input with .mbm extension)")
    ap.add_argument("--fit", metavar="WxH[,WxH...]",
                    help="make one bitmap per size from every input: scaled down to fit and centred")
    ap.add_argument("--no-mask", action="store_true", help="colour bitmaps only, no masks from alpha")
    ap.add_argument("--alpha-threshold", type=int, default=128, metavar="N",
                    help="alpha value from which a pixel counts as visible (1-255, default 128)")
    ap.add_argument("--uncompressed", action="store_true", help="store the bitmaps without RLE compression")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args(argv)
    if not 1 <= a.alpha_threshold <= 255:
        ap.error("--alpha-threshold must be between 1 and 255")
    out = a.output or os.path.splitext(a.inputs[0])[0] + ".mbm"
    try:
        sizes = [parse_size(s) for s in a.fit.split(",")] if a.fit else None
        mbm = convert(a.inputs, sizes, mask=not a.no_mask, threshold=a.alpha_threshold,
                      compress=not a.uncompressed, verbose=a.verbose)
    except (Png2MbmError, OSError) as e:
        sys.stderr.write("ngage-png2mbm: %s\n" % e)
        return 1
    tmp = out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(mbm)
    os.replace(tmp, out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
