# Splits the strings into numbered batches for translating: exe strings first (by address), then the scenario.
import json, sys, os
sys.stdout.reconfigure(encoding='utf-8')
here = os.path.dirname(os.path.abspath(__file__)); root = os.path.dirname(here)
keep = json.load(open(os.path.join(root, 'strings_kept.json'), encoding='utf-8'))
exe = sorted([x for x in keep if x['file'] != 'D_SCE.BIN'], key=lambda x: x['offset'])
sce = sorted([x for x in keep if x['file'] == 'D_SCE.BIN'], key=lambda x: x['offset'])
order = exe + sce
size = 120
out = os.path.join(root, 'batches')
for b in range(0, len(order), size):
    n = b // size
    chunk = order[b:b + size]
    with open(os.path.join(out, '%03d.ja.txt' % n), 'w', encoding='utf-8') as f:
        for i, x in enumerate(chunk):
            f.write('%d\t%s\n' % (b + i, x['text'].replace('\n', ' / ')))
    json.dump({b + i: x['key'] for i, x in enumerate(chunk)}, open(os.path.join(out, '%03d.map.json' % n), 'w'))
print('batches', (len(order) + size - 1) // size, 'strings', len(order))
