#!/usr/bin/env python3
"""Make the small test pictures in tests/fixtures (our own content).  Needs Pillow.  BSD-2-Clause."""
import io
import os
import struct
import zlib

from PIL import Image, ImageDraw, PngImagePlugin

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fixtures")
os.makedirs(OUT, exist_ok=True)
W, H = 23, 17


def picture(mode="RGBA", w=W, h=H, shift=0):
    im = Image.new("RGBA", (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            alpha = 255 if x < w // 2 else (x * 255) // max(w - 1, 1)
            px[x, y] = ((x * 11 + shift) % 256, (y * 15) % 256, (x * y + 40) % 256, alpha)
    return im.convert(mode)


def path(name):
    return os.path.join(OUT, name)


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def png_raw(name, w, h, depth, color, rows, extra=b"", interlace=0):
    raw = b"".join(b"\0" + r for r in rows)
    with open(path(name), "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, color, 0, 0, interlace))
                + extra + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def exif(orientation=6, order="<", gps=True):
    """A TIFF block with IFD0, an Exif IFD and a GPS IFD."""
    e = order

    def ifd(entries, start, next_ifd=0):
        n = len(entries)
        head = struct.pack(e + "H", n)
        data = b""
        body = b""
        data_at = start + 2 + 12 * n + 4
        for tag, typ, count, value in entries:
            if len(value) <= 4:
                field = value.ljust(4, b"\0")
            else:
                field = struct.pack(e + "I", data_at + len(data))
                data += value + (b"\0" if len(value) & 1 else b"")
            body += struct.pack(e + "HHI", tag, typ, count) + field
        return head + body + struct.pack(e + "I", next_ifd) + data

    def a(text):
        b = text.encode() + b"\0"
        return (2, len(b), b)

    def s(v):
        return (3, 1, struct.pack(e + "H", v))

    def lg(v):
        return (4, 1, struct.pack(e + "I", v))

    def r(*pairs):
        return (5, len(pairs), b"".join(struct.pack(e + "II", n, d) for n, d in pairs))

    def build(exif_at, gps_at):
        ifd0 = [(0x010F, *a("pearOS")), (0x0110, *a("Test Camera")), (0x0112, *s(orientation)), (0x011A, *r((300, 1))),
                (0x011B, *r((300, 1))), (0x0128, *s(2)), (0x0131, *a("make-fixtures")), (0x0132, *a("2026:12:29 10:11:12")),
                (0x8769, *lg(exif_at))]
        if gps:
            ifd0.append((0x8825, *lg(gps_at)))
        return ifd(ifd0, 8)

    exif_entries = [(0x829A, *r((1, 125))), (0x829D, *r((28, 10))), (0x8827, *s(200)), (0x9000, 7, 4, b"0232"),
                    (0x9003, *a("2026:12:29 10:11:12")), (0x920A, *r((50, 1))), (0x9286, 7, 13, b"ASCII\0\0\0hello"),
                    (0xA002, *lg(W)), (0xA003, *lg(H))]
    gps_entries = [(0, 1, 4, b"\2\3\0\0"), (1, *a("N")), (2, *r((44, 1), (25, 1), (3000, 100))), (3, *a("E")),
                   (4, *r((26, 1), (6, 1), (0, 1))), (5, 1, 1, b"\0"), (6, *r((85, 1)))]
    zero = build(0, 0)
    exif_at = 8 + len(zero)
    exif_block = ifd(exif_entries, exif_at)
    gps_at = exif_at + len(exif_block)
    gps_block = ifd(gps_entries, gps_at) if gps else b""
    head = (b"II*\0" if e == "<" else b"MM\0*") + struct.pack(e + "I", 8)
    return head + build(exif_at, gps_at) + exif_block + gps_block


# PNG
picture("RGBA").save(path("rgba.png"))
picture("RGB").save(path("rgb.png"), dpi=(144, 144))
picture("L").save(path("gray.png"))
picture("LA").save(path("graya.png"))
picture("RGB").convert("P", palette=Image.ADAPTIVE, colors=16).save(path("pal.png"))
p = picture("RGB").convert("P", palette=Image.ADAPTIVE, colors=8)
p.save(path("pal-trns.png"), transparency=2)
picture("1").save(path("bit1.png"))
png_raw("rgb16.png", 5, 4, 16, 2, [b"".join(struct.pack(">HHH", x * 13000, y * 21000, 1234) for x in range(5)) for y in range(4)])
png_raw("rgba16.png", 5, 4, 16, 6, [b"".join(struct.pack(">HHHH", x * 13000, y * 21000, 1234, 20000 + x * 11000) for x in range(5)) for y in range(4)])
png_raw("gray16.png", 5, 4, 16, 0, [b"".join(struct.pack(">H", x * 13000 + y) for x in range(5)) for y in range(4)])
info = PngImagePlugin.PngInfo()
info.add_text("Title", "A title")
info.add_text("Author", "pearOS")
info.add_text("Description", "A description")
info.add_text("Software", "make-fixtures")
info.add(b"gAMA", struct.pack(">I", 45455))
picture("RGB").save(path("text.png"), pnginfo=info)
png_raw("exif.png", 4, 3, 8, 2, [b"\x20\x40\x60" * 4] * 3, chunk(b"eXIf", exif(3)))
picture("RGB").save(path("srgb.png"), pnginfo=(lambda i: (i.add(b"sRGB", b"\0"), i)[1])(PngImagePlugin.PngInfo()))
frames = [picture("RGBA", shift=n * 70) for n in range(3)]
frames[0].save(path("anim.png"), save_all=True, append_images=frames[1:], duration=[100, 20, 300], loop=2)

# JPEG
picture("RGB", 40, 32).save(path("rgb.jpg"), quality=92)
picture("RGB", 40, 32).save(path("prog.jpg"), quality=80, progressive=True, dpi=(96, 96))
picture("L", 40, 32).save(path("gray.jpg"), quality=92)
picture("CMYK", 24, 16).save(path("cmyk.jpg"), quality=92)
picture("RGB", 40, 32).save(path("exif.jpg"), quality=92, exif=b"Exif\0\0" + exif(6))
picture("RGB", 40, 32).save(path("exif-be.jpg"), quality=92, exif=b"Exif\0\0" + exif(8, ">", False), comment=b"a comment")

# TIFF
picture("RGB").save(path("rgb.tif"))
picture("RGBA").save(path("rgba.tif"), compression="tiff_lzw")
picture("L").save(path("gray.tif"), compression="tiff_adobe_deflate", dpi=(150, 150))
picture("RGB").convert("P", palette=Image.ADAPTIVE, colors=16).save(path("pal.tif"))
picture("CMYK").save(path("cmyk.tif"), compression="packbits")
picture("1").save(path("bit1.tif"), compression="group4")
pages = [picture("RGB", 12, 8), picture("RGB", 20, 10, 90), picture("L", 7, 5)]
pages[0].save(path("pages.tif"), save_all=True, append_images=pages[1:])
picture("I;16" if False else "L").convert("I;16").save(path("gray16.tif"))

# GIF
picture("RGB").convert("P", palette=Image.ADAPTIVE, colors=32).save(path("still.gif"))
g = [picture("RGB", shift=n * 80).convert("P", palette=Image.ADAPTIVE, colors=32) for n in range(3)]
g[0].save(path("anim.gif"), save_all=True, append_images=g[1:], duration=[100, 20, 500], loop=0)
g[0].save(path("trans.gif"), transparency=1)
t = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
ImageDraw.Draw(t).rectangle((2, 2, 9, 9), fill=(200, 20, 30, 255))
t2 = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
ImageDraw.Draw(t2).rectangle((6, 6, 13, 13), fill=(20, 200, 30, 255))
t.save(path("anim-trans.gif"), save_all=True, append_images=[t2], duration=200, disposal=1)

# BMP
picture("RGB").save(path("rgb.bmp"))


# ICNS: PNG entries, and the old packed RGB + mask entries
def png_bytes(im):
    b = io.BytesIO()
    im.save(b, "PNG")
    return b.getvalue()


def icns(name, entries):
    body = b"".join(t + struct.pack(">I", len(d) + 8) + d for t, d in entries)
    with open(path(name), "wb") as f:
        f.write(b"icns" + struct.pack(">I", len(body) + 8) + body)


def packbits(data):
    """The run-length code of is32/il32/it32."""
    out = bytearray()
    i = 0
    while i < len(data):
        run = 1
        while i + run < len(data) and run < 130 and data[i + run] == data[i]:
            run += 1
        if run >= 3:
            out += bytes((run + 125, data[i]))
            i += run
            continue
        j = i
        while j < len(data) and j - i < 128 and not (j + 2 < len(data) and data[j] == data[j + 1] == data[j + 2]):
            j += 1
        out += bytes((j - i - 1,)) + data[i:j]
        i = j
    return bytes(out)


def old(size):
    im = picture("RGBA", size, size)
    return (b"".join(packbits(im.getchannel(c).tobytes()) for c in "RGB"), im.getchannel("A").tobytes())


icns("png.icns", [(b"ic11", png_bytes(picture("RGBA", 32, 32))), (b"ic12", png_bytes(picture("RGBA", 64, 64))),
                  (b"ic07", png_bytes(picture("RGBA", 128, 128)))])
r16, a16 = old(16)
r32, a32 = old(32)
icns("old.icns", [(b"is32", r16), (b"s8mk", a16), (b"il32", r32), (b"l8mk", a32)])

# broken input
open(path("truncated.png"), "wb").write(open(path("rgb.png"), "rb").read()[:60])
open(path("truncated.jpg"), "wb").write(open(path("rgb.jpg"), "rb").read()[:500])
open(path("garbage.bin"), "wb").write(bytes(range(200)))
open(path("empty.bin"), "wb").write(b"")

# WebP
picture("RGB", 40, 32).save(path("lossy.webp"), quality=80)
picture("RGBA", 40, 32).save(path("lossless.webp"), lossless=True)
picture("RGBA", 40, 32).save(path("alpha.webp"), quality=80)
picture("RGB", 40, 32).save(path("exif.webp"), quality=80, exif=exif(6))
w = [picture("RGBA", shift=n * 70) for n in range(3)]
w[0].save(path("anim.webp"), save_all=True, append_images=w[1:], duration=[100, 20, 300], loop=2, lossless=True)
# (the HEIC pictures were drawn by us and encoded on a Mac by macOS: there is no HEIC writer here)


# ICO: PNG entries, bitmap entries with their masks, and the old 8 and 24 bit ones
def ico(name, entries):
    head = struct.pack("<HHH", 0, 1, len(entries))
    at = 6 + 16 * len(entries)
    table = body = b""
    for (side, bits, data) in entries:
        table += struct.pack("<BBBBHHII", side & 255, side & 255, 0, 0, 1, bits, len(data), at)
        body += data
        at += len(data)
    with open(path(name), "wb") as f:
        f.write(head + table + body)


def dib(side, bits):
    """A BMP entry: header with twice the height, pixels bottom up, then the one-bit mask."""
    im = picture("RGBA", side, side)
    head = struct.pack("<IiiHHIIiiII", 40, side, side * 2, 1, bits, 0, 0, 0, 0, 0, 0)
    pal = b""
    rows = b""
    if bits == 8:
        q = im.convert("RGB").convert("P", palette=Image.ADAPTIVE, colors=256)
        p = q.getpalette()
        p += [0] * (768 - len(p))
        pal = b"".join(bytes((p[3 * i + 2], p[3 * i + 1], p[3 * i], 0)) for i in range(256))
    for y in range(side - 1, -1, -1):
        row = b""
        for x in range(side):
            r, g, b, a = im.getpixel((x, y))
            row += bytes((q.getpixel((x, y)),)) if bits == 8 else bytes((b, g, r, a))[: bits // 8]
        rows += row + b"\0" * (-len(row) % 4)
    mask = b""
    for y in range(side - 1, -1, -1):
        v = 0
        for x in range(side):
            v = v << 1 | (x < 3 and y < 3)
        size = (side + 31) // 32 * 4
        mask += (v << (size * 8 - side)).to_bytes(size, "big")
    return (side, bits, head + pal + rows + mask)


ico("png.ico", [(16, 32, png_bytes(picture("RGBA", 16, 16))), (48, 32, png_bytes(picture("RGBA", 48, 48)))])
ico("bmp.ico", [dib(16, 32), dib(32, 32)])
ico("old.ico", [dib(16, 8), dib(24, 24)])
