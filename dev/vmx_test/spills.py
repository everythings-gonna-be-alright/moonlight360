# For a disassembled function: vector stores to the stack and how soon each slot is read back (in instructions).
import re, sys
ins=[]
for l in open(sys.argv[1]):
    m=re.match(r'\s*([0-9a-f]+):\s+(?:[0-9a-f]{2} ){4}\s*(\S+)\s*(.*)',l.rstrip('\n'))
    if m: ins.append((m.group(1),m.group(2),m.group(3)))
reg={}      # register -> stack offset it holds the address of
last={}
near=[]; stores=0; loads=0
for i,(a,op,args) in enumerate(ins):
    p=[x.strip() for x in args.split(',')]
    if op=='addi' and len(p)==3 and p[1]=='r1':
        reg[p[0]]=int(p[2],0); continue
    if op=='li' and len(p)==2:
        reg[p[0]]=('li',int(p[1],0)); continue
    if op in('stvx','lvx') and len(p)==3:
        slot=None
        if p[1]=='0' and isinstance(reg.get(p[2]),int): slot=reg[p[2]]
        elif p[1]=='r1' and isinstance(reg.get(p[2]),tuple): slot=reg[p[2]][1]
        if slot is None: continue
        if op=='stvx': last[slot]=i; stores+=1
        else:
            loads+=1
            if slot in last: near.append((i-last[slot],a,slot))
    elif p and p[0] in reg and op not in('stvx','lvx','cmpwi','cmpdi'):
        reg.pop(p[0],None)
near.sort()
print(len(ins),'instructions;',stores,'stack stores,',loads,'stack loads')
print('distances store -> load:',[d for d,_,_ in near])
