# For each function in a disassembly: a scalar load that reads what a scalar store wrote at most NEAR instructions
# before, through the same base register (not redefined between) and an overlapping offset. On Xenon each is a
# wait for the store (about 43 cycles). Straight-line only: the scan forgets stores at a call or an unconditional
# branch. Usage: objdump -d x.o | python3 lhs.py [NEAR] [function-regex]
import re, sys, collections
NEAR = int(sys.argv[1]) if len(sys.argv) > 1 else 10
FILT = re.compile(sys.argv[2]) if len(sys.argv) > 2 else None
ST = {'stb':1,'sth':2,'stw':4,'std':8,'stfd':8,'stfs':4,'stwu':4,'stbu':1,'sthu':2}
LD = {'lbz':1,'lhz':2,'lwz':4,'ld':8,'lha':2,'lwa':4,'lfd':8,'lfs':4,'lbzu':1,'lhzu':2,'lwzu':4}
def scan(name, ins, out):
    stores = []  # (i, base, lo, hi, text)
    hits = []
    for i, (addr, op, args) in enumerate(ins):
        p = [x.strip() for x in args.split(',')] if args else []
        if op in ('bl', 'b', 'blr', 'bctr', 'bctrl', 'blrl'):
            stores = []; continue
        m = re.match(r'(-?\d+)\((r\d+)\)', p[1]) if len(p) > 1 else None
        if op in ST and m:
            off, base = int(m.group(1)), m.group(2)
            stores.append((i, base, off, off + ST[op], addr))
            if op.endswith('u'): stores = [s for s in stores if s[1] != base or s[0] == i]
            continue
        if op in LD and m:
            off, base = int(m.group(1)), m.group(2)
            for j, b, lo, hi, a in reversed(stores):
                if i - j > NEAR: break
                if b == base and lo < off + LD[op] and off < hi:
                    hits.append((a, addr, i - j, base == 'r1')); break
        # a register written here invalidates stores based on it
        if p and re.fullmatch(r'r\d+', p[0]) and op not in ST and not op.startswith('cmp') and not op.startswith('stv'):
            stores = [s for s in stores if s[1] != p[0]]
    if hits: out.append((len(hits), name, hits, len(ins)))
out = []; name = None; ins = []
for l in sys.stdin:
    m = re.match(r'[0-9a-f]+ <(\S+)>:', l)
    if m:
        if name and (not FILT or FILT.search(name)): scan(name, ins, out)
        name = m.group(1); ins = []; continue
    m = re.match(r'\s*([0-9a-f]+):\s+(?:[0-9a-f]{2} ){4}\s*(\S+)\s*(.*)', l)
    if m: ins.append((m.group(1), m.group(2), m.group(3).split('#')[0].split('<')[0].strip()))
if name and (not FILT or FILT.search(name)): scan(name, ins, out)
out.sort(reverse=True)
for n, name, hits, total in out[:60]:
    stack = sum(1 for h in hits if h[3])
    print(f'{n:4d} ({stack:3d} on the stack) of {total:6d} instr  {name}')
    if FILT:
        for a, b, d, s in hits: print(f'        store {a} -> load {b} ({d} later){" stack" if s else ""}')
