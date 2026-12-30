"""PPM (P6, 8-bit) -> PNG, standard library only. Optional box downscale and contact sheets.

Usage:
  python tools/ppm2png.py in.ppm out.png [--scale N]
  python tools/ppm2png.py --sheet out.png cols in1.ppm in2.ppm ... [--scale N]
"""
import struct
import sys
import zlib


def read_ppm(path):
    with open(path, 'rb') as f:
        data = f.read()
    parts, i = [], 0
    while len(parts) < 4:  # magic, width, height, maxval (comments skipped)
        while data[i:i + 1].isspace():
            i += 1
        if data[i:i + 1] == b'#':
            while data[i:i + 1] not in (b'\n', b''):
                i += 1
            continue
        j = i
        while not data[j:j + 1].isspace():
            j += 1
        parts.append(data[i:j])
        i = j
    i += 1
    assert parts[0] == b'P6' and int(parts[3]) == 255, 'P6 8-bit only'
    w, h = int(parts[1]), int(parts[2])
    return w, h, data[i:i + w * h * 3]


def downscale(w, h, px, n):
    if n <= 1:
        return w, h, px
    W, H = w // n, h // n
    out = bytearray(W * H * 3)
    for y in range(H):
        for x in range(W):
            acc = [0, 0, 0]
            for dy in range(n):
                row = ((y * n + dy) * w + x * n) * 3
                for dx in range(n):
                    o = row + dx * 3
                    acc[0] += px[o]; acc[1] += px[o + 1]; acc[2] += px[o + 2]
            o = (y * W + x) * 3
            k = n * n
            out[o], out[o + 1], out[o + 2] = acc[0] // k, acc[1] // k, acc[2] // k
    return W, H, bytes(out)


def write_png(path, w, h, px):
    raw = b''.join(b'\x00' + px[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def main():
    args = sys.argv[1:]
    scale = 1
    if '--scale' in args:
        k = args.index('--scale')
        scale = int(args[k + 1])
        del args[k:k + 2]
    if args[0] == '--sheet':
        out, cols, ins = args[1], int(args[2]), args[3:]
        imgs = [downscale(*read_ppm(p), scale) for p in ins]
        w, h = imgs[0][0], imgs[0][1]
        rows = (len(imgs) + cols - 1) // cols
        W, H = w * cols, h * rows
        sheet = bytearray(W * H * 3)
        for n, (iw, ih, px) in enumerate(imgs):
            ox, oy = (n % cols) * w, (n // cols) * h
            for y in range(min(ih, h)):
                o = ((oy + y) * W + ox) * 3
                sheet[o:o + min(iw, w) * 3] = px[y * iw * 3:y * iw * 3 + min(iw, w) * 3]
        write_png(out, W, H, bytes(sheet))
    else:
        w, h, px = downscale(*read_ppm(args[0]), scale)
        write_png(args[1], w, h, px)


if __name__ == '__main__':
    main()
