# todo.py NNN...: the batch lines that have no English yet.
import sys, os
sys.stdout.reconfigure(encoding='utf-8')
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
for b in sys.argv[1:]:
    done = set()
    en = os.path.join(root, 'batches', b + '.en.txt')
    if os.path.exists(en):
        done = {l.split('\t', 1)[0] for l in open(en, encoding='utf-8') if '\t' in l}
    for l in open(os.path.join(root, 'batches', b + '.ja.txt'), encoding='utf-8'):
        if l.split('\t', 1)[0] not in done:
            print(l, end='')
