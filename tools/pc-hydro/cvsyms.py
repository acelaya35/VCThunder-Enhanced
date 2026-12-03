import struct,sys,collections
d=open(sys.argv[1],'rb').read()
B=0x19cd50
assert d[B:B+4]==b'NB11'
lfo=struct.unpack_from('<I',d,B+4)[0]; o=B+lfo
hl,el,n=struct.unpack_from('<HHI',d,o)
ents=[struct.unpack_from('<HHII',d,o+hl+i*el) for i in range(n)]
kinds=collections.Counter(e[0] for e in ents); print({hex(k):v for k,v in kinds.items()}, file=sys.stderr)
syms=[]
for sub,mod,lf,cb in ents:
    if sub in (0x12a,0x129):  # globalpub, globalsym
        p=B+lf; symhash,addrhash,cbsym,cbsh,cbah=struct.unpack_from('<HHIII',d,p); p+=16; end=p+cbsym
        while p<end:
            ln,ty=struct.unpack_from('<HH',d,p)
            if ty in (0x0203,0x1009,0x0201,0x1007,0x0202,0x1008):  # pub32/gdata32/ldata32 variants
                if ty in (0x0203,0x0201,0x0202):
                    off,seg,typ=struct.unpack_from('<IHH',d,p+4); nl=d[p+12]; name=d[p+13:p+13+nl]
                else:
                    typ,off,seg=struct.unpack_from('<IIH',d,p+4); nl=d[p+14]; name=d[p+15:p+15+nl]
                syms.append((seg,off,name.decode('latin1'),ty))
            p+=ln+2
seen=set()
for seg,off,name,ty in sorted(set(syms)):
    print('%d %08x %s'%(seg,off,name))
