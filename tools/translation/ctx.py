# ctx.py BATCH IDX...: shows the raw bytes around a batch string in its file, to see what precedes a fragment.
import json, sys, os
sys.stdout.reconfigure(encoding='utf-8')
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
b = sys.argv[1]
keys = json.load(open(os.path.join(root, 'batches', b + '.map.json')))
recs = {r['key']: r for r in json.load(open(os.path.join(root, 'strings_kept.json'), encoding='utf-8'))}
for idx in sys.argv[2:]:
    r = recs[keys[idx]]
    data = open(os.path.join(root, 'disc', r['file']), 'rb').read()
    o = r['offset']
    print(idx, r['file'], hex(o), r['text'].replace('\n', ' / '))
    print('   before:', data[max(0, o - 48):o].hex(' '))
