# images.py DISC_FOLDER SOURCE OUT [PREVIEWS]: writes translation/images.txt from a list of the pictures to change.
#
# SOURCE lines: FILE OFFSET INDEX (FILE "dump:dumps/<hash>.bin" reads a pack dumped by MewMewCli --dump-text from
# the folder, OFFSET then unused) [box=x,y,w,h] [text=auto|*|i,j,...] [fill=n] [outline=n] [scale=n] | English
#   scale=m: 3x5 capitals for 8 pixel labels; scale=b: letters with an edge all round for 8 pixel labels (fill = letters,
#   outline = edge below and right, hl=n the edge above and left).
#   FILE OFFSET: where the LZSS stream of the pack starts in the game's data file (the folder holds the files copied
#   from the disc). INDEX: the image in the pack. Without box=, the box is found from the text indices.
#   sure=i,j,...: the indices only the writing has, for writing over a figure: then the writing is those and the other
#   text indices joined to them (up to 8 pixels out), and it is filled in from the pixels around it (not by rows).
#   text=auto finds the indices that are the writing: those that occur (nearly) only inside the box. text=* clears
#   the whole box (busy backgrounds).
# OUT gets one line per picture: hash of the unpacked pack, index, box, fill, outline, text indices, scale, English.
# Nothing of the game's pictures is written to OUT. With PREVIEWS, a before/after PNG of each picture goes there
# (for checking; keep those out of the repository).
import sys, os, struct, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

def fnv(b):
    h = 0xCBF29CE484222325
    for x in b:
        h ^= x; h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h

def unpack(src, pos):
    out = bytearray(); mask = 0x80; ctrl = 0
    def bit():
        nonlocal mask, ctrl, pos
        mask = (mask << 1) & 0xFFFF
        if mask & 0x100:
            mask = 1; ctrl = src[pos]; pos += 1
        ctrl = (ctrl << 1) & 0xFFFF
        return (ctrl >> 8) & 1
    while True:
        if bit():
            out.append(src[pos]); pos += 1; continue
        if bit():
            v = src[pos] << 8 | src[pos + 1]; pos += 2
            off = (v >> 3) - 0x2000; n = v & 7
            if n: n += 2
            else:
                n = src[pos]; pos += 1
                if n == 0: break
                n += 1
        else:
            n = ((bit() << 1) | bit()) + 2
            off = src[pos] - 256; pos += 1
        start = len(out) + off
        for i in range(n):
            k = start + i
            out.append(out[k] if k >= 0 else 0)
    return bytes(out)

def entries(pack):
    count = struct.unpack_from('<H', pack, 2)[0]
    res = []
    for i in range(count):
        off, a, b, w, h = struct.unpack_from('<IHHHH', pack, 4 + i * 16)
        res.append((off, w, h))
    return res

def pixels(pack, e, four):
    off, w, h = e
    if four:
        px = []
        for b in pack[off:off + w * h // 2]: px += [b & 15, b >> 4]
        return px
    return list(pack[off:off + w * h])

def analyse(px, w, h, box, text, given=()):
    """Box, text indices, fill and outline for the writing in the picture."""
    total = collections.Counter(px)
    def inside(x, y, b): return b[0] <= x < b[0] + b[2] and b[1] <= y < b[1] + b[3]
    if box is None:
        # The middle 70% of the width, all rows, to start; then the bounding box of the text indices.
        box = (int(w * 0.15), 0, int(w * 0.7), h)
    counts = collections.Counter(px[y * w + x] for y in range(h) for x in range(w) if inside(x, y, box))
    if text == 'auto':
        # Writing on its own (the usual case): everything but the background, the commonest colour on the border.
        border = collections.Counter([px[x] for x in range(w)] + [px[(h - 1) * w + x] for x in range(w)] +
                                     [px[y * w] for y in range(h)] + [px[y * w + w - 1] for y in range(h)])
        bg = border.most_common(1)[0][0]
        tset = sorted(v for v in total if v != bg)
        box = (0, 0, w, h)
    elif text == 'inside':
        # Writing among decorations: the colours found (nearly) only in the middle of the picture.
        tset = [v for v, n in counts.items() if n >= 0.9 * total[v] and n >= 6]
    elif text.startswith('notregion:'):
        # Background sampled from a clean part of the picture: text=notregion:x0,y0,x1,y1 keeps the colours found
        # there (3 pixels or more); everything else in the box is the writing.
        x0, y0, x1, y1 = (int(v) for v in text[10:].split(','))
        found = collections.Counter(px[y * w + x] for y in range(y0, y1) for x in range(x0, x1))
        tset = sorted(v for v in counts if found[v] < 3)
    elif text.startswith('not:'):
        # Colours of an 8 bit picture's background: text=not:R,G,B;... makes everything else in the box the writing
        # (entries within 10 of a background colour are kept).
        n = len(entries(PACK)); po = 4 + n * 16 + 4
        pal = [struct.unpack_from('<H', PACK, po + i * 2)[0] for i in range(256)]
        keep = [tuple(int(v) for v in c.split(',')) for c in text[4:].split(';')]
        def bgc(i):
            r, g, b = (pal[i] & 31) * 8, ((pal[i] >> 5) & 31) * 8, ((pal[i] >> 10) & 31) * 8
            return any(abs(r - R) + abs(g - G) + abs(b - B) <= 10 for R, G, B in keep)
        tset = sorted(v for v in counts if not bgc(v))
    elif text.startswith('rgb'):
        # Colours of an 8 bit picture: text=rgb:R,G,B;R,G,B... takes the palette entries within 48 of any of them.
        n = len(entries(PACK)); po = 4 + n * 16 + 4
        pal = [struct.unpack_from('<H', PACK, po + i * 2)[0] for i in range(256)]
        want = [tuple(int(v) for v in c.split(',')) for c in text[4:].split(';')]
        def near(i):
            r, g, b = (pal[i] & 31) * 8, ((pal[i] >> 5) & 31) * 8, ((pal[i] >> 10) & 31) * 8
            return any(abs(r - R) + abs(g - G) + abs(b - B) <= 48 for R, G, B in want)
        tset = sorted(v for v in counts if near(v))
    elif text == '*':
        tset = []
    else:
        tset = [int(t) for t in text.split(',')]
    T = set(tset) if tset else set(counts)
    if tset and 'box' not in given and any(px[y * w + x] in set(tset) for y in range(h) for x in range(w) if inside(x, y, box)):
        xs = [x for y in range(h) for x in range(w) if inside(x, y, box) and px[y * w + x] in T]
        ys = [y for y in range(h) for x in range(w) if inside(x, y, box) and px[y * w + x] in T]
        box = (max(0, min(xs) - 1), max(0, min(ys) - 1), min(w, max(xs) + 2) - max(0, min(xs) - 1), min(h, max(ys) + 2) - max(0, min(ys) - 1))
    # Outline: the text index that most often touches something else; fill: the one most often surrounded by text.
    edge = collections.Counter(); core = collections.Counter()
    for y in range(h):
        for x in range(w):
            v = px[y * w + x]
            if v not in T or not inside(x, y, box): continue
            nb = [px[yy * w + xx] for xx, yy in ((x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1)) if 0 <= xx < w and 0 <= yy < h]
            if all(n in T for n in nb): core[v] += 1
            else: edge[v] += 1
    outline = edge.most_common(1)[0][0] if edge else 0
    fill = next((v for v, _ in core.most_common() if v != outline), outline)
    return box, tset, fill, outline

FONT = None
def text_width(english, scale):
    # Widest line of the English in the game's label lettering (bold: one more pixel a letter), at a scale.
    global FONT
    if FONT is None:
        import re
        src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'runtime', 'game', 'font.cpp'), encoding='utf-8').read()
        FONT = {m.group(1)[-1]: len(m.group(2)) for m in re.finditer(r"\{ '(\\?.)', \d+, \{ \"([.#]+)\"", src)}
        FONT[' '] = 2
    return max(sum(FONT.get(c, 3) + 2 for c in line) for line in english.split('|')) * scale

def main():
    folder, source, out = sys.argv[1:4]
    previews = sys.argv[4] if len(sys.argv) > 4 else None
    files = {}
    lines = ['# Pictures with English drawn in: hash of the unpacked pack, image, box x y w h, fill, outline, text indices',
             '# (* = clear the box), scale | English. Made by tools/translation/images.py; nothing of the pictures is here.']
    for raw in open(source, encoding='utf-8'):
        raw = raw.rstrip('\n')
        if not raw.strip() or raw.startswith('#'): continue
        spec, english = (raw.split(' | ', 1) + [''])[:2] if ' | ' in raw else (raw.rstrip(' |'), '')
        parts = spec.split()
        f, offset, index = parts[0], int(parts[1]), int(parts[2])
        opts = dict(p.split('=', 1) for p in parts[3:])
        if f.startswith('dump:'):
            # A pack as the game unpacked it (MewMewCli --dump-text writes <hash>.bin): for packs that only unpack
            # correctly in place (their matches reach into what the buffer held before).
            pack = open(os.path.join(folder, f[5:]), 'rb').read()
        else:
            data = files.setdefault(f, open(os.path.join(folder, f), 'rb').read())
            pack = unpack(data, offset)
        four = pack[0:1] == b'q'
        e = entries(pack)[index]
        px = pixels(pack, e, four)
        w, h = e[1], e[2]
        box = tuple(int(v) for v in opts['box'].split(',')) if 'box' in opts else None
        global PACK
        PACK = pack
        box, tset, fill, outline = analyse(px, w, h, box, opts.get('text', 'auto'), opts)
        def colour(spec, default):
            # A colour index, or rgb:R,G,B for the nearest entry of an 8 bit picture's palette.
            if spec is None: return default
            if not spec.startswith('rgb:'): return int(spec)
            r, g, b = (int(v) for v in spec[4:].split(','))
            n = len(entries(pack)); po = 4 + n * 16 + 4
            pal = [struct.unpack_from('<H', pack, po + i * 2)[0] for i in range(256)]
            return min(range(1, 256), key=lambda i: ((pal[i] & 31) * 8 - r) ** 2 + (((pal[i] >> 5) & 31) * 8 - g) ** 2 + (((pal[i] >> 10) & 31) * 8 - b) ** 2)
        fill = colour(opts.get('fill'), fill); outline = colour(opts.get('outline'), outline)
        scale = opts.get('scale', 'auto')
        if scale == 'auto':
            # Double size when it fits; tall letters (double height) when only the width is short; else normal.
            nlines = len(english.split('|'))
            if box[3] >= 26 and text_width(english, 2) + 4 <= box[2] and 22 * nlines <= box[3] + 4:
                scale = '2'
            elif box[3] >= 26 and text_width(english, 1) + 4 <= box[2] and 22 * nlines <= box[3] + 4:
                scale = '1x2'
            else:
                scale = '1'
        lines.append('%016x %d %d %d %d %d %d %d %s %s | %s' % (fnv(pack), index, box[0], box[1], box[2], box[3], fill, outline,
                     ','.join(map(str, tset)) if tset else '*', scale + (' @' + opts['draw'] if 'draw' in opts else '') + (' #' + opts['bg'] if 'bg' in opts else '') + (' v' if opts.get('dir') == 'v' else '') + (' ^' + opts['hl'] if 'hl' in opts else '') + (' ~' + opts['sure'] if 'sure' in opts else ''), english))
        if previews:
            preview(previews, f, offset, index, pack, e, four, px, box)
    open(out, 'w', encoding='utf-8', newline='\n').write('\n'.join(lines) + '\n')
    print(len(lines) - 2, 'pictures')

def preview(folder, f, offset, index, pack, e, four, px, box):
    from PIL import Image, ImageDraw
    import colorsys
    os.makedirs(folder, exist_ok=True)
    w, h = e[1], e[2]
    if four:
        pal = [(0, 0, 0)] + [tuple(int(c * 255) for c in colorsys.hsv_to_rgb((i * 7 % 15) / 15.0, 0.7, 1.0)) for i in range(15)]
    else:
        n = len(entries(pack)); po = 4 + n * 16 + 4
        pal = [((c & 31) << 3, ((c >> 5) & 31) << 3, ((c >> 10) & 31) << 3) for c in (struct.unpack_from('<H', pack, po + i * 2)[0] for i in range(256))]
    im = Image.new('RGB', (w, h)); im.putdata([pal[v] for v in px])
    s = 3 if w < 200 else 1
    im = im.resize((w * s, h * s), Image.NEAREST)
    ImageDraw.Draw(im).rectangle([box[0] * s, box[1] * s, (box[0] + box[2]) * s - 1, (box[1] + box[3]) * s - 1], outline=(255, 255, 255))
    im.save(os.path.join(folder, '%s_%d_%d.png' % (f[2:5], offset, index)))

if __name__ == '__main__':
    main()
