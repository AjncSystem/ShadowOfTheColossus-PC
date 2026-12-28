"""The game's 64 KiB page allocator (eboot 0x19e00) with the port's patch (sotc_modes.POOL_FIX).

The patch's encoding is always checked. The allocator loop itself is run by a small interpreter over
the player's own eboot, which is not in the repository: SOTC_TEST_ELF=<out/eboot.elf> and the capstone
module, else that part is skipped."""
from paths import ROOT
import os
import struct
import sys
import unittest

sys.path.insert(0, str(ROOT / 'scripts'))
import sotc_modes  # noqa: E402

try:
    import capstone
    from capstone.x86 import X86_OP_IMM, X86_OP_REG
except ImportError:
    capstone = None

ELF = os.environ.get('SOTC_TEST_ELF', '')
SITE = sotc_modes.POOL_FIX[0] - sotc_modes.BASE
PATCH = sotc_modes.POOL_FIX[2]
M = (1 << 64) - 1
CODE = b''
cs = None


def load_code():
    global CODE, cs
    with open(ELF, 'rb') as f:
        raw = f.read()
    first = struct.unpack_from('<Q', raw, 0x20)[0]
    CODE = raw[struct.unpack_from('<Q', raw, first + 8)[0]:][:0x20000]
    cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    cs.detail = True


sub={}
for i,n in enumerate('rax rbx rcx rdx rsi rdi rbp rsp'.split()):
    sub[n]=(n,64); sub['e'+n[1:]]=(n,32)
for a in 'abcd': sub[a+'l']=('r'+a+'x',8)
for a in('si','di','bp','sp'): sub[a+'l']=('r'+a,8)
for i in range(8,16):
    sub['r%d'%i]=('r%d'%i,64); sub['r%dd'%i]=('r%d'%i,32); sub['r%db'%i]=('r%d'%i,8)
class Crash(Exception): pass
def run(patch,need,gathered,primary,fallback,which,trace=False):
    """primary/fallback: dict(free=list of (start,len) bits set, tally=int, chunks=[(page,pages)])"""
    code=bytearray(CODE); code[SITE:SITE+len(patch)]=patch
    mem={}
    def w(a,v,s=8):
        for i in range(s): mem[a+i]=(v>>(8*i))&255
    def r(a,s=8):
        if 0x10000<=a<0x20000: return int.from_bytes(code[a:a+s],'little')
        if a<0x1000 or a>M-0x1000: raise Crash('access %#x at rip %#x'%(a&M,ip))
        return sum(mem.get(a+i,0)<<(8*i) for i in range(s))
    T=0x1000000000; WORDS=0x8f0
    glob=0x1a275+7+0x2de27fc
    base_ptr=0x1a4d8+7+0x2de2591
    w(glob,T)
    w(0x1a4c9+7+0x2de25a8,T); w(0x1a4f3+7+0x2de257e,T); w(base_ptr,0x5000000000)
    PA=T+160*which; FB=T+160*(3-which)
    for at,p,k in((PA,primary,0),(FB,fallback,1)):
        bm=0x2000000000+0x10000*k; w(at+0x50,bm); w(at+0x58,WORDS,4); w(at+0x60,WORDS*64); w(at+0x74,p['tally'],4); w(at+0x78,which,4)
        bits=0
        for s,l in p['free']: bits|=((1<<l)-1)<<s
        for i in range(WORDS): w(bm+8*i,(bits>>(64*i))&M)
        sent=at+0x28
        nodes=[0x3000000000+0x100000*k+0x1000*j for j in range(len(p['chunks']))]
        # list link object embedded at node+0x20: [0]=owner node, [8]=prev, [0x10]=next
        links=[n+0x20 for n in nodes]+[sent]
        w(sent,0); w(sent+0x10,links[0])
        for n,(pg,cnt),nx in zip(nodes,p['chunks'],links[1:]):
            w(n+0x20,n); w(n+0x30,nx); w(n+0x50,cnt<<16); w(n+0x58,cnt<<16); w(n+0x60,pg)
    R=dict.fromkeys('rax rbx rcx rdx rsi rdi rbp rsp r8 r9 r10 r11 r12 r13 r14 r15'.split(),0)
    F=dict(z=0,c=0,s=0,o=0)
    R['rbp']=0x4000000000; R['rsp']=R['rbp']-0x80
    blk=0x4100000000; w(R['rbp']-0x50,blk)
    R['r14']=PA; R['r13']=need; w(R['rbp']-0x40,need); w(R['rbp']-0x44,0xffffffff,4)
    R['rbx']=0x6000000000+(gathered<<16); R['rcx']=gathered
    w(R['rbp']-0x80,160*(3-which)); w(R['rbp']-0x68,R['rbx']); w(R['rbp']-0x60,gathered)
    maps=[]; ip=0x1a1ae; steps=0; carved=[]
    def g(n): b,s=sub[n]; return R[b]&((1<<s)-1)
    def st(n,v):
        b,s=sub[n]
        if s==8: R[b]=(R[b]&~255)|(v&255)
        else: R[b]=v&((1<<s)-1)
    def ea(o,i):
        m=o.mem; a=m.disp
        if m.base: a+= i.address+i.size if i.reg_name(m.base)=='rip' else g(i.reg_name(m.base))
        if m.index: a+=g(i.reg_name(m.index))*m.scale
        return a&M
    def rd(o,i):
        if o.type==X86_OP_REG: return g(i.reg_name(o.reg))
        if o.type==X86_OP_IMM: return o.imm&((1<<(8*o.size))-1)
        return r(ea(o,i),o.size)
    def wr(o,i,v):
        v&=(1<<(8*o.size))-1
        if o.type==X86_OP_REG: st(i.reg_name(o.reg),v)
        else: w(ea(o,i),v,o.size)
    def fl(v,s,c=0,o=0): F.update(z=int(v&((1<<s)-1)==0),s=(v>>(s-1))&1,c=int(c),o=int(o))
    def cond(k):
        return {'e':F['z'],'ne':not F['z'],'b':F['c'],'ae':not F['c'],'be':F['c'] or F['z'],'a':not(F['c'] or F['z']),
          'l':F['s']!=F['o'],'ge':F['s']==F['o'],'g':not F['z'] and F['s']==F['o'],'le':F['z'] or F['s']!=F['o'],'ns':not F['s'],'s':F['s']}[k]
    while ip!=0x1a62d:
        steps+=1
        if steps>200000: return 'LOOP',maps,carved
        i=next(cs.disasm(bytes(code[ip:ip+16]),ip)); m=i.mnemonic; o=i.operands; nxt=ip+i.size
        if trace: print(hex(ip),m,i.op_str)
        s=8*o[0].size if o else 0
        if m in('mov','movabs'): wr(o[0],i,rd(o[1],i))
        elif m=='movsxd':
            v=rd(o[1],i); wr(o[0],i,v-(1<<32) if v>>31&1 else v)
        elif m=='lea': wr(o[0],i,ea(o[1],i))
        elif m=='nop': pass
        elif m=='test': fl(rd(o[0],i)&rd(o[1],i),s)
        elif m in('cmp','sub'):
            a,b=rd(o[0],i),rd(o[1],i); v=(a-b)&((1<<s)-1)
            fl(v,s,a<b,((a^b)&(a^v))>>(s-1)&1)
            if m=='sub': wr(o[0],i,v)
        elif m=='add':
            a,b=rd(o[0],i),rd(o[1],i); v=a+b; fl(v,s,v>>s,((~(a^b))&(a^v))>>(s-1)&1); wr(o[0],i,v)
        elif m in('xor','or','and'):
            a,b=rd(o[0],i),rd(o[1],i); v={'xor':a^b,'or':a|b,'and':a&b}[m]; fl(v,s); wr(o[0],i,v)
        elif m=='not': wr(o[0],i,~rd(o[0],i))
        elif m=='neg': v=-rd(o[0],i); fl(v,s,v!=0); wr(o[0],i,v)
        elif m in('inc','dec'): 
            c=F['c']; v=rd(o[0],i)+(1 if m=='inc' else -1); fl(v,s,c); wr(o[0],i,v)
        elif m=='shl': 
            n=rd(o[1],i)&(63 if s==64 else 31); v=rd(o[0],i)<<n; 
            if n: fl(v,s); 
            wr(o[0],i,v)
        elif m=='shr':
            n=rd(o[1],i)&(63 if s==64 else 31); v=rd(o[0],i)>>n
            if n: fl(v,s)
            wr(o[0],i,v)
        elif m=='lzcnt': v=rd(o[1],i); wr(o[0],i,s-v.bit_length())
        elif m=='blsi': v=rd(o[1],i); wr(o[0],i,v&-v)
        elif m=='andn': v=(~rd(o[1],i))&rd(o[2],i); fl(v,s); wr(o[0],i,v)
        elif m.startswith('set'): wr(o[0],i,int(bool(cond(m[3:]))))
        elif m.startswith('cmov'):
            v=rd(o[1],i) if cond(m[4:]) else rd(o[0],i); wr(o[0],i,v)
        elif m=='jmp': nxt=o[0].imm
        elif m=='call':
            t=o[0].imm
            if t==0x1af80: R['rax']=0; w(T+0x2102f0,0,4)
            elif t==0x1abf0:
                p=g('rdi'); pg=g('rdx'); n=g('rcx')>>16; node=g('rsi'); carved.append((pg,n))
                bm=r(p+0x50)
                for b in range(pg,pg+n): w(bm+8*(b>>6),r(bm+8*(b>>6))|1<<(b&63))
                w(p+0x74,r(p+0x74,4)+n,4)
                left=r(node+0x50)-(n<<16)
                w(node+0x50,left); w(node+0x58,left); w(node+0x60,pg+n)
                if not left:
                    w(p+0x38,r(node+0x30)); 
                R['rax']=node if left else 0
            else: raise SystemExit('call %x'%t)
        elif m[0]=='j':
            if cond(m[1:]): nxt=o[0].imm
        else: raise SystemExit('unhandled %s %s'%(m,i.op_str))
        if ip==0x1a50f: maps.append(((g('rbx')-0x6000000000)>>16,(g('r12')-0x5000000000)>>16,g('r13')>>16))
        ip=nxt
    return 'ok',maps,carved


class PatchTests(unittest.TestCase):
    def test_encoding(self):
        self.assertEqual(len(PATCH), len(sotc_modes.POOL_FIX[1]))
        self.assertEqual(PATCH[:9], bytes.fromhex('31c0' '41894674' '8b4da0'))
        self.assertEqual(PATCH[9], 0xe9)
        self.assertEqual(SITE + 14 + struct.unpack_from('<i', PATCH, 10)[0], 0x1a1e0)


@unittest.skipIf(not ELF or capstone is None, 'needs SOTC_TEST_ELF and capstone')
class AllocatorTests(unittest.TestCase):
    ROOM = {'free': [(0, 64)], 'tally': 64, 'chunks': []}

    @classmethod
    def setUpClass(cls):
        load_code()

    def check(self, need, gathered, primary, fallback=None):
        state, maps, _carved = run(PATCH, need, gathered, primary, fallback or self.ROOM, 2)
        self.assertEqual(state, 'ok')
        at = gathered
        for va, _phys, count in maps:  # one after another, no page past the block
            self.assertEqual(va, at)
            at += count
        self.assertEqual(at, need)

    def test_tally_zero_is_untouched(self):
        self.check(8, 0, {'free': [], 'tally': 0, 'chunks': [(0, 512)]})

    def test_drifted_tally(self):
        self.check(8, 0, {'free': [], 'tally': 5, 'chunks': [(0, 512)]})
        self.check(16, 14, {'free': [], 'tally': 5, 'chunks': [(0, 512)]})
        self.check(16, 0, {'free': [(3, 6)], 'tally': 9, 'chunks': [(64, 256)]})

    def test_no_chunk_left_uses_the_other_pool(self):  # the state of the crash in #558
        self.check(16, 14, {'free': [], 'tally': 5, 'chunks': []})
        self.check(16, 14, {'free': [], 'tally': 5, 'chunks': []},
                   {'free': [], 'tally': 3, 'chunks': [(0, 64)]})

    def test_nothing_left_still_stops(self):  # real exhaustion is the game's own null read
        empty = {'free': [], 'tally': 5, 'chunks': []}
        with self.assertRaises(Crash):
            run(PATCH, 16, 14, empty, empty, 2)


if __name__ == '__main__':
    unittest.main()
