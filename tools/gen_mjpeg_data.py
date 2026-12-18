#!/usr/bin/env python3
"""Regenera tests/mjpeg_data.h (JPEG de prueba 64x48, con y sin DHT) y
src/webcam_mjpeg_dht.h (tablas Huffman estandar T.81 Anexo K). Requiere Pillow."""
import io, struct
from PIL import Image

W, H = 64, 48
im = Image.new("RGB", (W, H))
px = im.load()
for y in range(H):
    for x in range(W):
        px[x, y] = (x * 4 % 256, y * 5 % 256, 128 if (x // 8 + y // 8) % 2 else 40)
buf = io.BytesIO()
im.save(buf, "JPEG", quality=85, subsampling=2, optimize=False)
jpg = buf.getvalue()

i, segs = 2, []
while i < len(jpg):
    marker = jpg[i + 1]
    if marker == 0xDA:
        break
    length = struct.unpack(">H", jpg[i + 2:i + 4])[0]
    segs.append((marker, jpg[i:i + 2 + length]))
    i += 2 + length
nodht = jpg[:2] + b"".join(s for m, s in segs if m != 0xC4) + jpg[i:]

def carr(name, d):
    rows = ",\n".join(", ".join("0x%02x" % x for x in d[k:k + 16]) for k in range(0, len(d), 16))
    return "static const unsigned char %s[%d] = {\n%s\n};\n" % (name, len(d), rows)

with open("tests/mjpeg_data.h", "w") as f:
    f.write("/* Generado por tools/gen_mjpeg_data.py. */\n#define TEST_JPEG_W %d\n#define TEST_JPEG_H %d\n" % (W, H))
    f.write(carr("test_jpeg_full", jpg) + carr("test_jpeg_nodht", nodht))

dht = b"".join(s for m, s in segs if m == 0xC4)
with open("src/webcam_mjpeg_dht.h", "w") as f:
    f.write("/* Generado por tools/gen_mjpeg_data.py: tablas Huffman estandar (ITU-T T.81, Anexo K).\n"
            " * Muchas webcams emiten MJPEG sin segmento DHT; se inyectan antes de decodificar. */\n")
    f.write(carr("webcam_std_dht", dht))
