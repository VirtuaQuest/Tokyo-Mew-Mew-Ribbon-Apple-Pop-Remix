import sys, os, re, json
sys.path.insert(0, os.path.dirname(__file__))
sys.stdout.reconfigure(encoding='utf-8')
from table import decode, TABLE
def fnv(b):
    h = 0xCBF29CE484222325
    for x in b:
        h ^= x; h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h
def runs(d):
    out = []; i = 0; n = len(d)
    while i < n - 1:
        j = i; chars = 0
        while j < n - 1:
            b = d[j]
            if 0xF0 <= b <= 0xFA: j += 2; chars += 1
            elif b in (0xFD, 0xFB, 0xFE): j += 1
            elif b == 0xFC: j += 3
            elif b == 0x00 and j > i: j += 1                      # a space (an indent after a line break too)
            elif 0x01 <= b <= 0x4F and j > i: j += 1; chars += 1    # one-byte letters, digits and signs
            else: break
        if chars >= 1 and j < n and d[j] == 0xFF and 0xF0 <= d[i] <= 0xFA and d[i + 2] != 0x00:
            out.append((i, j + 1, chars)); i = j + 1
        else:
            i += 1
    return out
disc = sys.argv[1]; out = sys.argv[2]
entries = {}
for f in ('D_SCE.BIN', 'SLPM_871.78'):
    d = open(os.path.join(disc, f), 'rb').read()
    for s, e, n in runs(d):
        b = d[s:e]
        key = fnv(b)
        text = decode(b)
        if key not in entries:
            # One-byte codes just before the start are drawn too but left out of the key (as the runtime does).
            k = s
            while k > 0 and s - k < 6 and 0x01 <= d[k - 1] <= 0x4F:
                k -= 1
            lead = decode(d[k:s]) if k < s and d[k - 1] in (0x00, 0xFF, 0xFD) else ''
            entries[key] = dict(key='%016x' % key, file=f, offset=s, chars=n, text=text, lead=lead, count=1)
        else:
            entries[key]['count'] += 1
json.dump(list(entries.values()), open(out, 'w', encoding='utf-8'), ensure_ascii=False, indent=0)
unknown = sum(len(re.findall(r'\{[0-9A-F]{3}\}', e['text'])) for e in entries.values())
print('unique strings', len(entries), 'chars', sum(e['chars'] for e in entries.values()), 'unknown glyphs', unknown)
by = {}
for e in entries.values(): by[e['file']] = by.get(e['file'], 0) + 1
print(by)
