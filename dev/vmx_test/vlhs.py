# Candidates for a vector load that waits on a vector store: in each function, an lvx within NEAR instructions after
# an stvx that shares a base or index register with it (the addresses may or may not be the same 16 bytes: read the
# code). Usage: objdump -d x.o | python3 vlhs.py [NEAR] [function-regex]
import re, sys
NEAR = int(sys.argv[1]) if len(sys.argv) > 1 else 6
FILT = re.compile(sys.argv[2]) if len(sys.argv) > 2 else None
out = []; name = None; ins = []
def scan(name, ins):
    hits = 0; last = []
    for i, (op, args) in enumerate(ins):
        p = [x.strip() for x in args.split(',')]
        if op in ('stvx', 'stvxl') and len(p) == 3: last.append((i, set(p[1:]) - {'0', 'r0'}))
        elif op in ('lvx', 'lvxl') and len(p) == 3:
            regs = set(p[1:]) - {'0', 'r0'}
            if any(i - j <= NEAR and regs & r for j, r in last[-4:]): hits += 1
        elif op in ('bl', 'blr', 'b'): last = []
    if hits: out.append((hits, name, len(ins)))
for l in sys.stdin:
    m = re.match(r'[0-9a-f]+ <(\S+)>:', l)
    if m:
        if name and (not FILT or FILT.search(name)): scan(name, ins)
        name = m.group(1); ins = []; continue
    m = re.match(r'\s*([0-9a-f]+):\s+(?:[0-9a-f]{2} ){4}\s*(\S+)\s*(.*)', l)
    if m: ins.append((m.group(2), m.group(3).split('#')[0].split('<')[0].strip()))
if name and (not FILT or FILT.search(name)): scan(name, ins)
out.sort(reverse=True)
for n, name, total in out[:40]: print(f'{n:4d} of {total:6d} instr  {name}')
