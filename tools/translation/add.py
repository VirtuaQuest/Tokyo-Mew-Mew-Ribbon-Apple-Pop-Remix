# add.py FILE: appends "index<TAB>English" lines to the right batch's .en.txt (batch = index // 120), replacing an
# existing line for the same index.
import sys, os, collections
sys.stdout.reconfigure(encoding='utf-8')
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
new = collections.defaultdict(dict)
for line in open(sys.argv[1], encoding='utf-8'):
    line = line.rstrip('\n')
    if '\t' not in line: continue
    i, t = line.split('\t', 1)
    new['%03d' % (int(i) // 120)][int(i)] = t
for b, rows in new.items():
    p = os.path.join(root, 'batches', b + '.en.txt')
    cur = {}
    if os.path.exists(p):
        for l in open(p, encoding='utf-8'):
            l = l.rstrip('\n')
            if '\t' in l: i, t = l.split('\t', 1); cur[int(i)] = t
    cur.update(rows)
    with open(p, 'w', encoding='utf-8', newline='\n') as f:
        for i in sorted(cur): f.write('%d\t%s\n' % (i, cur[i]))
    print(b, len(rows), 'added,', len(cur), 'total')
