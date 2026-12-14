# fit.py REPO: wraps every English entry like runtime/game/text.cpp does and lists the ones with more lines on a page
# than the original had (at least 3 for dialogue), so they can be shortened.
import re, sys, os, json, glob
sys.stdout.reconfigure(encoding='utf-8')
here = os.path.dirname(os.path.abspath(__file__)); root = os.path.dirname(here)
repo = sys.argv[1]
src = open(os.path.join(repo, 'runtime', 'game', 'font.cpp'), encoding='utf-8').read()
W = {}
for m in re.finditer(r"\{ '(\\?.)', \d+, \{ \"([.#]+)\"", src):
    ch = m.group(1)[-1]; W[ch] = len(m.group(2))
W[' '] = 2
def adv(c):
    if c in '\u2665\u2661\u266a\u266b': return 8
    return W.get(c, 3) + 1
def width(s): return sum(adv(c) for c in s)
def wrap(text, w):
    lines = ['']; i = 0
    lead = len(text) - len(text.lstrip(' '))
    lines[0] = text[:lead]; words = text[lead:].split(' ')
    for word in words:
        cand = lines[-1] + (' ' if lines[-1].strip() else '') + word if lines[-1] else word
        if lines[-1] and width(cand) > w: lines.append(word)
        else: lines[-1] = cand
    return lines
recs = {r['key']: r for r in json.load(open(os.path.join(root, 'strings_kept.json'), encoding='utf-8'))}
keys = {}
for m in glob.glob(os.path.join(root, 'batches', '*.map.json')): keys.update(json.load(open(m)))
bad = 0
for en in sorted(glob.glob(os.path.join(root, 'batches', '*.en.txt'))):
    for line in open(en, encoding='utf-8'):
        if '\t' not in line: continue
        idx, t = line.rstrip('\n').split('\t', 1)
        r = recs[keys[idx]]; ja = r['text']
        jpages = ja.split('\n--\n')
        jlines = max(p.count('\n') + 1 for p in jpages)
        def jw(l): return sum(8 if c.isascii() else 12 for c in re.sub(r'\{FC ....\}', '', l))
        widest = max(jw(l) for l in ja.replace('\n--\n', '\n').split('\n'))
        typed = r['file'] == 'D_SCE.BIN' and ja.startswith(('\u300c', '\uff08', '\u300e'))  # opening quote or bracket
        w = max(widest, 240 if (jlines > 1 or typed) else 0); w = max(w, 24)
        cap = max(jlines, 3 if typed else 1)
        t = re.sub(r'\{PAD (\d+)\}', lambda m: ' ' * (int(m.group(1)) // 3), t)
        for page in t.split('|--|'):
            n = 0
            for part in page.split('|'):
                n += 1 if ('{FC' in part or '{X' in part) else len(wrap(part, w))
            if n > cap:
                bad += 1
                print('%s\t%d>%d w%d\t%s' % (idx, n, cap, w, t))
print('over:', bad, file=sys.stderr)
