"""Font packs: turns a TTF/OTF font into the format the MTG Dial firmware draws (src/fontpack.h).

Used by the flasher (your own fonts) and by tools/make_fonts.py (the built-in ones).

A pack holds one typeface at the five sizes the screens use, as run-length coded 16-level
gray glyphs. Everything is little-endian:
  header  magic, version, role count, length, scale x10 (10 = M5 Dial, 15 = knob), name
  roles   per size: glyph table offset, first character, count, metrics
  glyphs  per character: data offset, width, height, x offset, top above baseline, advance
  data    bytes of (level << 4 | run - 1); a low nibble of 15 means 16 + the next byte
"""
import struct

MAGIC = 0x4647544D   # "MTGF"
VERSION = 1
HDR, ROLE, GLYPH = struct.Struct("<IHHIHH16s"), struct.Struct("<IBBBBHH"), struct.Struct("<IBBhhh")

SMALL, SMALL_BOLD, MEDIUM, LARGE, DIGITS = range(5)
# Height of a capital letter (for DIGITS: of the tallest number) in pixels.
SIZES = {10: (13, 13, 17, 25, 92), 15: (18, 18, 25, 35, 138)}
TEXT = (32, 126)
NUMBERS = (43, 58)   # + , - . / 0-9 :


class FontError(ValueError):
    pass


def _open(path, size, weight=None):
    from PIL import ImageFont
    try:
        f = ImageFont.truetype(path, size, layout_engine=ImageFont.Layout.BASIC)
    except OSError:
        raise FontError("That doesn't look like a font file (TTF or OTF).")
    axes = weight_axes(f)
    if axes and weight is not None:
        vals = []
        for a in axes:
            w = min(max(weight, a["minimum"]), a["maximum"]) if _is_weight(a) else a["default"]
            vals.append(w)
        f.set_variation_by_axes(vals)
    return f


def weight_axes(font):
    try:
        return font.get_variation_axes()
    except (OSError, NotImplementedError, AttributeError):
        return []


def _is_weight(axis):
    name = axis.get("name", b"")
    return (name.decode("latin-1") if isinstance(name, bytes) else str(name)).lower() == "weight"


def weight_range(path):
    """(lowest, highest) for a variable font with a weight axis, else None."""
    for a in weight_axes(_open(path, 40)):
        if _is_weight(a):
            return int(a["minimum"]), int(a["maximum"])
    return None


def font_name(path):
    return " ".join(_open(path, 40).getname()[0].split())


def _ascii(name, n):
    s = "".join(c if 32 <= ord(c) < 127 else "" for c in name).strip()
    return (s or "Custom")[:n].strip().encode("ascii")


def _missing(font):
    """Characters the font lacks: they all draw as the same 'missing' box (or nothing)."""
    def ink(ch):
        m = font.getmask(ch, mode="L")
        return m.size, bytes(m)
    box = ink("\uffff")
    return {c for c in range(33, 127) if ink(chr(c)) == box or not any(ink(chr(c))[1])}


def _rle(px):
    out, i, n = bytearray(), 0, len(px)
    while i < n:
        v, j = px[i], i + 1
        while j < n and px[j] == v and j - i < 271:
            j += 1
        run = j - i
        if run < 16:
            out.append(v << 4 | run - 1)
        else:
            out += bytes((v << 4 | 15, run - 16))
        i = j
    return bytes(out)


def _glyph(font, ch):
    """(width, height, x offset, top above baseline, advance, 0-15 levels)"""
    from PIL import Image, ImageDraw
    adv = int(round(font.getlength(ch)))
    x0, y0, x1, y1 = font.getbbox(ch, anchor="ls")
    if ch == " " or x1 <= x0 or y1 <= y0:
        return 0, 0, 0, 0, adv, b""
    im = Image.new("L", (x1 - x0, y1 - y0), 0)
    ImageDraw.Draw(im).text((-x0, -y0), ch, fill=255, font=font, anchor="ls")
    box = im.getbbox()
    if not box:
        return 0, 0, 0, 0, adv, b""
    im = im.crop(box)
    w, h = im.size
    return w, h, x0 + box[0], -(y0 + box[1]), adv, bytes((v * 15 + 127) // 255 for v in im.tobytes())


def _size_for(path, weight, target, chars):
    """Point size at which `chars` stand `target` pixels tall in total."""
    f = _open(path, 200, weight)
    boxes = [f.getbbox(c, anchor="ls") for c in chars]
    tall = max(b[3] for b in boxes) - min(b[1] for b in boxes)
    if tall <= 0:
        raise FontError("This font has no usable letters or numbers.")
    return 200.0 * target / tall


def build(path, scale, name=None, weight=None, light=None, size=1.0, max_bytes=None):
    """Returns the pack for one device. `weight` is for bold text and numbers, `light` for
    small text (variable fonts only); `size` makes everything a bit bigger or smaller."""
    probe = _open(path, 60, weight)
    missing = _missing(probe)
    if any(ord(c) in missing for c in "0123456789"):
        raise FontError("This font has no numbers, so it can't be used on the life counter.")
    if len([c for c in range(65, 91) if c in missing]) > 0 and len([c for c in range(97, 123) if c in missing]) > 0:
        raise FontError("This font is missing letters (A to Z), so it can't be used.")

    def stand_in(c):   # a character the font does have
        if c not in missing:
            return chr(c)
        other = chr(c).swapcase()
        if other != chr(c) and ord(other) not in missing:
            return other
        return {"+": "+", "-": "-"}.get(chr(c), " ")

    variable = weight_range(path) is not None
    roles, tables, data = [], [], bytearray()
    shared = None
    for role, target in enumerate(SIZES[scale]):
        w = light if role == SMALL and light is not None else weight
        if role == SMALL_BOLD and (not variable or light is None or light == weight):
            roles.append(roles[SMALL])     # one weight only: share the glyphs
            tables.append(None)
            continue
        digits = role == DIGITS
        target = min(int(round(target * (min(size, 1.0) if digits else size))), 160)
        pt = _size_for(path, w, target, "0123456789" if digits else "H" if ord("H") not in missing else "h")
        f = _open(path, pt, w)
        first, last = NUMBERS if digits else TEXT
        glyphs = []
        for c in range(first, last + 1):
            gw, gh, xo, top, adv, px = _glyph(f, stand_in(c))
            if gw > 255 or gh > 255:
                raise FontError("This font's characters are too wide for the screen.")
            glyphs.append((len(data), gw, gh, xo, top, adv))
            data += _rle(px)
        ref = [g for c, g in zip(range(first, last + 1), glyphs)
               if (48 <= c <= 57 if digits else 65 <= c <= 90) and g[2]]
        if digits:
            up, down = max(g[4] for g in ref), max(g[2] - g[4] for g in ref)
        else:
            up, down = target, 0
        base = min(255, max(g[4] for g in glyphs))
        # Text is centered on its line box, so size the box to center capitals (or numbers).
        height = max(1, 2 * base - up + down)
        roles.append((first, last - first + 1, up, base, height, int(pt * 1.2)))
        tables.append(glyphs)

    pos = HDR.size + ROLE.size * len(roles)
    offs = []
    for t in tables:
        offs.append(offs[SMALL] if t is None else pos)
        pos += 0 if t is None else GLYPH.size * len(t)
    total = pos + len(data)
    if max_bytes and total > max_bytes:
        raise FontError("This font is too detailed to fit on the device (%d KB, room for %d KB). "
                        "Try a smaller size or a simpler font." % (total // 1024, max_bytes // 1024))
    out = bytearray(HDR.pack(MAGIC, VERSION, len(roles), total, scale, 0, _ascii(name or font_name(path), 15)))
    for o, r in zip(offs, roles):
        out += ROLE.pack(o, *r)
    for t in tables:
        for g in t or ():
            out += GLYPH.pack(pos + g[0], *g[1:])
    return bytes(out + data)


class Pack:
    """Reads a pack back, to draw previews from exactly what the device gets."""

    def __init__(self, blob):
        self.blob = blob
        magic, ver, n, length, self.scale, _, name = HDR.unpack_from(blob, 0)
        if magic != MAGIC or length != len(blob):
            raise FontError("Not a font pack.")
        self.name = name.rstrip(b"\0").decode("ascii")
        self.roles = [ROLE.unpack_from(blob, HDR.size + ROLE.size * i) for i in range(n)]

    def _glyph(self, role, ch):
        off, first, count = self.roles[role][:3]
        i = ord(ch) - first
        return GLYPH.unpack_from(self.blob, off + GLYPH.size * (i if 0 <= i < count else 0))

    def width(self, role, text):
        return sum(self._glyph(role, c)[5] for c in text)

    def draw(self, img, role, text, cx, cy, color, max_w=None):
        """Centers `text` at (cx, cy) on an RGB image, shrinking it to max_w if needed."""
        from PIL import Image
        base, height = self.roles[role][4], self.roles[role][5]
        w = max(1, self.width(role, text))
        line = Image.new("L", (w + 80, height + 80), 0)
        x = 40
        for c in text:
            off, gw, gh, xo, top, adv = self._glyph(role, c)
            px = bytearray()
            while len(px) < gw * gh:
                b = self.blob[off]
                off += 1
                run = (b & 15) + 1
                if run == 16:
                    run += self.blob[off]
                    off += 1
                px += bytes(((b >> 4) * 17,)) * run
            if gw:
                g = Image.frombytes("L", (gw, gh), bytes(px))
                line.paste(255, (x + xo, 40 + base - top), g)
            x += adv
        if max_w and w > max_w:
            line = line.resize((max(1, line.width * max_w // w), max(1, line.height * max_w // w)), Image.LANCZOS)
        img.paste(color, (int(cx - line.width / 2), int(cy - line.height / 2)), line)


def preview(blob):
    """A round sample screen (RGB image at the device's size) drawn with a pack."""
    from PIL import Image, ImageDraw
    p = Pack(blob)
    k = p.scale / 10.0
    px = int(240 * k)
    img = Image.new("RGB", (px, px), (34, 34, 34))
    ImageDraw.Draw(img).ellipse((0, 0, px - 1, px - 1), fill=(0, 0, 0), outline=(48, 120, 255), width=int(9 * k))
    for role, text, y, color, room in (
            (SMALL, "LIFE", 32, (150, 150, 150), 110), (LARGE, "Player 2", 60, (48, 120, 255), 160),
            (DIGITS, "40", 122, (255, 255, 255), 190), (MEDIUM, "Commander", 184, (245, 180, 40), 150),
            (SMALL, "tap: next", 207, (150, 150, 150), 110)):
        p.draw(img, role, text, 120 * k, y * k, color, int(room * k))
    return img
