"""Builds the fonts that ship inside the firmware: fonts/dial.bin and fonts/knob.bin.

Run it after changing FONTS (needs Pillow):  python tools/make_fonts.py
Sources are in fonts/src, all under the SIL Open Font License (see the OFL files there).
Each .bin is a count, then that many offsets, then the packs (format: flasher/fontpack.py).
The order here is saved in people's settings, so only add to the end.
"""
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "flasher"))
import fontpack  # noqa: E402

FONTS = [  # name, file, bold weight, light weight, size
    ("Cinzel", "Cinzel.ttf", 800, 600, 1.0),
    ("Almendra", "Almendra-Bold.ttf", None, None, 1.0),
    ("Medieval", "MedievalSharp.ttf", None, None, 1.0),
    ("Oswald", "Oswald.ttf", 600, 450, 1.0),
    ("Exo 2", "Exo2.ttf", 700, 550, 1.0),
    ("Orbitron", "Orbitron.ttf", 800, 600, 0.92),
]

for out, scale in (("dial", 10), ("knob", 15)):
    packs = []
    for name, file, bold, light, size in FONTS:
        p = fontpack.build(os.path.join(ROOT, "fonts", "src", file), scale, name, bold, light, size)
        packs.append(p + b"\0" * (-len(p) % 4))
        print("%-5s %-10s %4d KB" % (out, name, len(p) // 1024))
    pos = 4 + 4 * len(packs)
    head = struct.pack("<I", len(packs))
    for p in packs:
        head += struct.pack("<I", pos)
        pos += len(p)
    with open(os.path.join(ROOT, "fonts", out + ".bin"), "wb") as f:
        f.write(head + b"".join(packs))
    print("%s.bin: %d KB" % (out, pos // 1024))
