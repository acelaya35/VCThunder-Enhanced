import re,sys
lines=[l.rstrip() for l in open('edl_all.txt') if l.strip()]
R32=['eax','ecx','edx','ebx','esp','ebp','esi','edi']
R8={'al':('eax',0),'cl':('ecx',0),'dl':('edx',0),'bl':('ebx',0),'ah':('eax',8)}
R16={'ax':'eax','cx':'ecx','dx':'edx','bx':'ebx','si':'esi','di':'edi'}
def mem_addr(s):
    s=s.strip('[]')
    s=s.replace('-','+-')
    parts=[p for p in s.split('+') if p]
    terms=[]
    for p in parts:
        neg=p.startswith('-'); p=p.lstrip('-')
        if '*' in p:
            r,k=p.split('*'); t='(%s*%s)'%(r,k)
        elif p in R32: t=p
        else: t='0x%xu'%int(p,16)
        terms.append(('-' if neg else '+')+t)
    return '(uint32_t)(0'+''.join(terms)+')'
def opnd(o):
    o=o.strip()
    m=re.match(r'(DWORD|WORD|BYTE) PTR (?:ds:)?(.*)',o)
    if m:
        sz={'DWORD':32,'WORD':16,'BYTE':8}[m.group(1)]; a=m.group(2)
        if a.startswith('0x'): a='['+a+']'
        return ('m',sz,mem_addr(a))
    if o in R32: return ('r',32,o)
    if o in R8: return ('r8',8,o)
    if o in R16: return ('r16',16,o)
    if o.startswith('[') : return ('m',32,mem_addr(o))
    return ('i',32,'0x%xu'%(int(o,16)&0xffffffff) if o.startswith('0x') else str(int(o)))
def rd(op):
    k,sz,v=op
    if k=='r': return v
    if k=='r8': r,sh=R8[v]; return '((%s>>%d)&0xff)'%(r,sh)
    if k=='r16': return '(%s&0xffff)'%R16[v]
    if k=='i': return v
    return {32:'RD32(%s)',16:'RD16(%s)',8:'RD8(%s)'}[sz]%v
def wr(op,val):
    k,sz,v=op
    if k=='r': return '%s=(uint32_t)(%s);'%(v,val)
    if k=='r8': r,sh=R8[v]; return '%s=(%s&~(0xffu<<%d))|(((uint32_t)(%s)&0xff)<<%d);'%(r,r,sh,val,sh)
    if k=='r16': r=R16[v]; return '%s=(%s&0xffff0000u)|((uint32_t)(%s)&0xffff);'%(r,r,val)
    return {32:'WR32(%s,%s);',16:'WR16(%s,%s);',8:'WR8(%s,%s);'}[sz]%(v,val)
def mask(sz): return {32:'0xffffffffu',16:'0xffffu',8:'0xffu'}[sz]
def sbit(sz): return {32:'0x80000000u',16:'0x8000u',8:'0x80u'}[sz]
out=[]
addrs=[]
for l in lines:
    m=re.match(r'([0-9a-f]+):\s+(\S+)\s*(.*)',l)
    if not m: continue
    addrs.append(int(m.group(1),16))
for l in lines:
    m=re.match(r'([0-9a-f]+):\s+(\S+)\s*(.*)',l)
    if not m: continue
    a=int(m.group(1),16); mn=m.group(2); args=m.group(3)
    if mn=='rep': mn='rep '+args.split()[0]; args=' '.join(args.split()[1:])
    ops=[opnd(x) for x in args.split(',')] if args and not mn.startswith('j') and mn!='call' and not mn.startswith('rep') else []
    out.append('L%x:'%a)
    if mn=='mov': out.append(wr(ops[0],rd(ops[1])))
    elif mn=='movsx': out.append(wr(ops[0],'(uint32_t)(int32_t)(int8_t)(%s)'%rd(ops[1])))
    elif mn=='lea': out.append(wr(ops[0],ops[1][2]))
    elif mn in('add','sub','and','or','xor','cmp','test'):
        sz=ops[0][1]; A=rd(ops[0]); B='((uint32_t)(%s)&%s)'%(rd(ops[1]),mask(sz))
        o={'add':'+','sub':'-','and':'&','or':'|','xor':'^','cmp':'-','test':'&'}[mn]
        out.append('{uint32_t a=%s,b=%s,r=(a%sb)&%s; ZF=(r==0); SF=(r&%s)!=0;'%(A,B,o,mask(sz),sbit(sz)))
        if mn in('sub','cmp'): out.append(' CF=(a<b); OF=(((a^b)&(a^r))&%s)!=0;'%sbit(sz))
        elif mn=='add': out.append(' CF=(r<a); OF=((~(a^b)&(a^r))&%s)!=0;'%sbit(sz))
        else: out.append(' CF=0; OF=0;')
        if mn not in('cmp','test'): out.append(wr(ops[0],'r'))
        out.append('}')
    elif mn in('shl','shr','sar'):
        sz=ops[0][1]; c=rd(ops[1]) if len(ops)>1 else '1'
        A=rd(ops[0])
        if mn=='shl': e='(uint32_t)(a<<n)'
        elif mn=='shr': e='(uint32_t)(a>>n)'
        else: e='(uint32_t)(((int32_t)a)>>n)'
        out.append('{uint32_t a=%s,n=(%s)&31; if(n){uint32_t r=%s&%s; ZF=(r==0); SF=(r&%s)!=0; %s}}'%(A,c,e,mask(sz),sbit(sz),wr(ops[0],'r')))
    elif mn=='neg':
        A=rd(ops[0]); out.append('{uint32_t a=%s,r=(0u-a); ZF=(r==0); SF=(r>>31)&1; CF=(a!=0); OF=(a==0x80000000u); %s}'%(A,wr(ops[0],'r')))
    elif mn=='inc': A=rd(ops[0]); out.append('{uint32_t r=%s+1; ZF=(r==0); SF=r>>31; %s}'%(A,wr(ops[0],'r')))
    elif mn=='dec': A=rd(ops[0]); out.append('{uint32_t r=%s-1; ZF=(r==0); SF=r>>31; %s}'%(A,wr(ops[0],'r')))
    elif mn=='not': A=rd(ops[0]); out.append(wr(ops[0],'~(%s)'%A))
    elif mn=='push': out.append('esp-=4; WR32(esp,%s);'%rd(ops[0]))
    elif mn=='pop': out.append(wr(ops[0],'RD32(esp)')+' esp+=4;')
    elif mn=='rep stos': out.append('while(ecx){WR32(edi,eax); edi+=4; ecx--;}')
    elif mn=='call':
        t=int(args.split()[0],16)
        if t==0x47eb70: out.append('esp-=eax;')
        else:
            nxt=addrs[addrs.index(a)+1]
            out.append('esp-=4; WR32(esp,0x%xu); goto L%x;'%(nxt,t))
    elif mn=='ret':
        n=int(args,16) if args else 0
        out.append('{uint32_t ra=RD32(esp); esp+=4+%d; if(ra==0xdeadbeefu) return eax; DISPATCH(ra);}'%n)
    elif mn.startswith('j'):
        t=int(args.split()[0],16)
        cond={'jmp':'1','je':'ZF','jne':'!ZF','jb':'CF','jae':'!CF','jbe':'(CF||ZF)','ja':'(!CF&&!ZF)',
              'jl':'(SF!=OF)','jge':'(SF==OF)','jle':'(ZF||SF!=OF)','jg':'(!ZF&&SF==OF)'}[mn]
        out.append('if(%s) goto L%x;'%(cond,t))
    else:
        raise SystemExit('unhandled '+l)
rets=set()
for l in lines:
    m=re.match(r'([0-9a-f]+):\s+call\s+0x([0-9a-f]+)',l)
    if m and m.group(2)!='47eb70':
        a=int(m.group(1),16); rets.add(addrs[addrs.index(a)+1])
disp='#define DISPATCH(ra) switch(ra){'+''.join('case 0x%xu: goto L%x;'%(r,r) for r in sorted(rets))+'default: abort();}'
src='''#include <stdint.h>
#include <stdlib.h>
#include <string.h>
uint8_t *M;
#define RD32(a) (*(uint32_t*)(M+(a)))
#define RD16(a) (*(uint16_t*)(M+(a)))
#define RD8(a) (*(uint8_t*)(M+(a)))
#define WR32(a,v) (*(uint32_t*)(M+(a))=(uint32_t)(v))
#define WR16(a,v) (*(uint16_t*)(M+(a))=(uint16_t)(v))
#define WR8(a,v) (*(uint8_t*)(M+(a))=(uint8_t)(v))
'''+disp+'''
/* edl_decode: Hydro.exe's 0x46efa0, lifted instruction by instruction. */
uint32_t edl_run(uint32_t src, uint32_t dst, uint32_t stack_top)
{
    uint32_t eax=0,ecx=src,edx=dst,ebx=0,esp=stack_top,ebp=0,esi=0,edi=0;
    int ZF=0,SF=0,CF=0,OF=0;
    (void)ebx;
    esp-=4; WR32(esp,0xdeadbeefu);
    goto L46efa0;
'''+'\n'.join('    '+x for x in out)+'''
    return eax;
}
'''
open('edl_lift.c','w').write(src)
print(len(out))
