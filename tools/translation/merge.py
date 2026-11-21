# Builds translation/english.txt from the batches' English (NNN.en.txt: "index<TAB>English", "|" forces a line
# break, a lone "--" between "|" starts a new page). Only keys and English go into the project.
import json, sys, os, glob, re
sys.stdout.reconfigure(encoding='utf-8')
here = os.path.dirname(os.path.abspath(__file__)); root = os.path.dirname(here)
repo = sys.argv[1]
entries = []
keys = {}
for m in glob.glob(os.path.join(root, 'batches', '*.map.json')):
    keys.update(json.load(open(m)))
for en in sorted(glob.glob(os.path.join(root, 'batches', '*.en.txt'))):
    for line in open(en, encoding='utf-8'):
        line = line.rstrip('\n')
        if not line.strip() or line.startswith('#'):
            continue
        idx, text = line.split('\t', 1)
        text = text.rstrip()
        # {PAD n}: spaces to move n pixels (a space advances 3), for labels the original pads with full-width spaces.
        text = re.sub(r'\{PAD (\d+)\}', lambda m: ' ' * (int(m.group(1)) // 3), text)
        if not text:
            continue
        entries.append((keys[idx], text))
with open(os.path.join(repo, 'translation', 'english.txt'), 'w', encoding='utf-8', newline='\n') as f:
    f.write('# English for Tokyo Mew Mew - Toujou! Shin Mew Mew (SLPM-87178).\n')
    f.write('# Each entry: "@" and the hash of the original string (64 bit FNV-1a of its bytes, see runtime/game/text.cpp),\n')
    f.write('# then the English. Lines are forced line breaks; a line "--" starts a new page; {FC xxxx} keeps an insertion\n')
    f.write('# from the original (a name or a number the game fills in). Nothing of the original text is in this file.\n\n')
    for key, text in entries:
        f.write('@%s\n' % key)
        for part in text.split('|'):
            f.write(part.rstrip() + '\n')
        f.write('\n')
print('merged', len(entries), 'strings')
