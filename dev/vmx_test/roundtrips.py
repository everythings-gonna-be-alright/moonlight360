# For each function in a disassembly: values that cross between integer and vector registers through the stack
# (a scalar store read back by a vector load, or a vector store read back by a scalar load) within NEAR instructions:
# each is a wait for the store on Xenon. Usage: objdump -d x.o | python3 roundtrips.py
import re, sys, collections
NEAR = 24
SC_ST = {'stb':1,'sth':2,'stw':4,'std':8,'stfd':8,'stfs':4}
SC_LD = {'lbz':1,'lhz':2,'lwz':4,'ld':8,'lha':2,'lwa':4,'lfd':8,'lfs':4}
V_LD = {'lvx':16,'lvebx':16,'lvehx':16,'lvewx':16,'lvxl':16}
V_ST = {'stvx':16,'stvebx':16,'stvehx':16,'stvewx':16}
def scan(name, ins, out):
    reg = {}
    sstores = []   # (i, lo, hi)
    vstores = []
    hits = collections.Counter()
    for i, (op, args) in enumerate(ins):
        p = [x.strip() for x in args.split(',')]
        if op == 'addi' and len(p) == 3 and p[1] == 'r1':
            try: reg[p[0]] = ('a', int(p[2], 0))
            except ValueError: pass
            continue
        if op == 'li' and len(p) == 2:
            try: reg[p[0]] = ('l', int(p[1], 0))
            except ValueError: pass
            continue
        slot = None
        if op in SC_ST or op in SC_LD:
            m = re.match(r'(-?\d+)\(r1\)', p[1]) if len(p) > 1 else None
            if m: slot = int(m.group(1))
            if slot is not None:
                size = (SC_ST.get(op) or SC_LD.get(op))
                if op in SC_ST:
                    sstores.append((i, slot, slot + size))
                else:
                    for j, lo, hi in vstores:
                        if i - j <= NEAR and lo < slot + size and slot < hi:
                            hits['vector store -> scalar load'] += 1; break
        elif (op in V_LD or op in V_ST) and len(p) == 3:
            if p[1] == '0' and reg.get(p[2], ('', 0))[0] == 'a': slot = reg[p[2]][1]
            elif p[1] == 'r1' and reg.get(p[2], ('', 0))[0] == 'l': slot = reg[p[2]][1]
            elif p[2] == 'r1' and reg.get(p[1], ('', 0))[0] == 'l': slot = reg[p[1]][1]
            if slot is not None:
                slot &= ~15
                if op in V_ST:
                    vstores.append((i, slot, slot + 16))
                else:
                    for j, lo, hi in sstores:
                        if i - j <= NEAR and lo < slot + 16 and slot < hi:
                            hits['scalar store -> vector load'] += 1; break
                    for j, lo, hi in vstores:
                        if i - j <= 6 and lo == slot:
                            hits['vector store -> vector load (<= 6)'] += 1; break
        if p and p[0] in reg and op not in SC_ST and op not in V_ST and op not in ('cmpwi', 'cmpdi', 'cmplwi'):
            reg.pop(p[0], None)
    if hits: out.append((sum(hits.values()), name, dict(hits), len(ins)))
out = []; name = None; ins = []
for l in sys.stdin:
    m = re.match(r'[0-9a-f]+ <(\S+)>:', l)
    if m:
        if name: scan(name, ins, out)
        name = m.group(1); ins = []; continue
    m = re.match(r'\s*[0-9a-f]+:\s+(?:[0-9a-f]{2} ){4}\s*(\S+)\s*(.*)', l.rstrip('\n'))
    if m: ins.append((m.group(1), m.group(2)))
if name: scan(name, ins, out)
for n, name, hits, size in sorted(out, reverse=True)[:int(sys.argv[1]) if len(sys.argv) > 1 else 60]:
    print(n, name, f'({size} instructions)', hits)
