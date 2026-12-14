# The game's character codes as text.
import os
HERE = os.path.dirname(os.path.abspath(__file__))
# Codes 200-24F hold hiragana and 250-29F katakana, in Unicode order without the small wa and the old wi/we.
# From 2A0 come these signs, in the game's order.
HIRA = ''.join(chr(c) for c in range(0x3041, 0x3094) if c not in (0x308E, 0x3090, 0x3091))
KATA = ''.join(chr(c) for c in range(0x30A1, 0x30F4) if c not in (0x30EE, 0x30F0, 0x30F1))
SYM = "\u3090\u3091\u30f0\u30f1\u3094\u30f4\u308e\u30f5\u30f6\u30ee\u30f6\u30fc\u3001\u3002\uff1f\uff01\u3000\u30fb\u2026\uff08\uff09\u300c\u300d\u300e\u300f\uff1c\uff1e\u201c\u201d\u203c\u2049\u2048\uff5e\u221e\u25cb\u00d7\u25b3\u25a1\u2665\u339c\u339e\u2192\u2190\u266a\uff06\u2500"
# kanji_rows.txt (each line: first code in hex, a space, then that row's characters) is the game font's kanji order,
# written out by hand from the font. It is not in the repository; without it, kanji show as {code}.
KANJI = os.path.join(HERE, 'kanji_rows.txt')
def build():
    t = {}
    assert len(HIRA) == 80, len(HIRA)
    assert len(KATA) == 80, len(KATA)
    for i, ch in enumerate(HIRA): t[0x200 + i] = ch
    for i, ch in enumerate(KATA): t[0x250 + i] = ch
    for i, ch in enumerate(SYM): t[0x2A0 + i] = ch
    for line in open(KANJI, encoding='utf-8') if os.path.exists(KANJI) else []:
        line = line.strip()
        if not line: continue
        code, chars = line.split(' ', 1)
        for i, ch in enumerate(chars):
            if ch != '\u25a0': t[int(code, 16) + i] = ch
    return t
TABLE = build()
# One-byte codes: A-Z from 01, a-z from 1B (unconfirmed), 0-9 from 36; a few signs.
SINGLE = {0x40: '.', 0x45: '/', 0x46: '=', 0x47: '+', 0x48: '-', 0x4A: '%'}  # 45 and 46 are guesses
def single(x):
    if x == 0x00: return ' '
    if 0x01 <= x <= 0x1A: return chr(0x40 + x)
    if 0x1B <= x <= 0x34: return chr(0x61 + x - 0x1B)
    if 0x36 <= x <= 0x3F: return chr(0x30 + x - 0x36)
    return SINGLE.get(x, '{%02X}' % x)
def decode(b, show_controls=True):
    out = []; i = 0
    while i < len(b):
        x = b[i]
        if 0xF0 <= x <= 0xFA and i + 1 < len(b):
            code = ((x << 8 | b[i + 1]) + 0x1100) & 0xFFFF
            out.append(TABLE.get(code, '{%03X}' % code)); i += 2; continue
        if x == 0xFC and i + 2 < len(b):
            out.append('{FC %02X%02X}' % (b[i + 1], b[i + 2])); i += 3; continue
        if x == 0xFD: out.append('\n'); i += 1; continue
        if x == 0xFE: out.append('\n--\n'); i += 1; continue
        if x == 0xFB: out.append('{FB}'); i += 1; continue
        if x == 0xFF: break
        out.append(single(x)); i += 1
    return ''.join(out)
