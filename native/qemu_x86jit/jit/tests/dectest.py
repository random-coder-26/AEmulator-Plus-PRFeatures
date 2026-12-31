import ctypes, sys, collections, capstone
from capstone import x86 as cx
lib = ctypes.CDLL('./libdec.so')
lib.dec.argtypes=[ctypes.c_char_p,ctypes.c_int,ctypes.c_uint64,ctypes.c_int,ctypes.POINTER(ctypes.c_int)]
def sect(path, name='.text'):
    import subprocess,re
    out=subprocess.check_output(['objdump','-h',path]).decode()
    for l in out.splitlines():
        p=l.split()
        if len(p)>6 and p[1]==name:
            size=int(p[2],16); off=int(p[5],16); vma=int(p[3],16)
            return open(path,'rb').read()[off:off+size], vma
def flagmap(ef):
    rd=wr=0
    for bit,f in ((cx.X86_EFLAGS_TEST_CF,1),(cx.X86_EFLAGS_TEST_PF,2),(cx.X86_EFLAGS_TEST_AF,4),(cx.X86_EFLAGS_TEST_ZF,8),(cx.X86_EFLAGS_TEST_SF,16),(cx.X86_EFLAGS_TEST_OF,32),(cx.X86_EFLAGS_TEST_DF,64)):
        if ef&bit: rd|=f
    for pre in ('MODIFY','RESET','SET','UNDEFINED'):
        for nm,f in (('CF',1),('PF',2),('AF',4),('ZF',8),('SF',16),('OF',32),('DF',64)):
            a=getattr(cx,f'X86_EFLAGS_{pre}_{nm}',0)
            if a and ef&a: wr|=f
    return rd,wr
def run(path, m64, limit):
    data,vma=sect(path)
    md=capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64 if m64 else capstone.CS_MODE_32)
    md.detail=True
    out=(ctypes.c_int*8)()
    st=collections.Counter(); bad=[]; unsup=collections.Counter()
    n=0
    for ins in md.disasm(data[:limit],vma):
        n+=1
        off=ins.address-vma
        l=lib.dec(data[off:off+15],len(data[off:off+15]),ins.address,m64,out)
        if l==0: st['unsup']+=1; unsup[ins.mnemonic]+=1; continue
        st['dec']+=1
        if l!=ins.size: st['LENBAD']+=1; bad.append(('len',ins.address,ins.mnemonic,ins.op_str,l,ins.size,data[off:off+ins.size].hex()))
        # flag masks
        rd,wr=flagmap(ins.eflags)
        fr,fw,fu=out[1],out[2],out[3]
        if (fr&~64)&~rd and ins.mnemonic not in('jmp',) : 
            st['FR_extra']+=1; bad.append(('fr_extra',ins.address,ins.mnemonic,ins.op_str,hex(fr),hex(rd)))
        if rd&~fr&0x3f and not ins.mnemonic.startswith('rep'):
            st['FR_missing']+=1; bad.append(('fr_missing',ins.address,ins.mnemonic,ins.op_str,hex(fr),hex(rd)))
        if ((fw|fu)&0x3f)&~wr: st['FW_extra']+=1; bad.append(('fw_extra',ins.address,ins.mnemonic,ins.op_str,hex(fw|fu),hex(wr)))
        if wr&~(fw|fu)&0x3f and not (out[0] in (26,27,28,29,30,31,32,33,34)) : st['FW_missing']+=1; bad.append(('fw_missing',ins.address,ins.mnemonic,ins.op_str,hex(fw|fu),hex(wr)))
    return n,st,bad,unsup
path,m64,limit=sys.argv[1],int(sys.argv[2]),int(sys.argv[3])
n,st,bad,unsup=run(path,m64,limit)
print(path,'insns',n,dict(st))
print('top unsupported:',unsup.most_common(25))
seen=collections.Counter()
for b in bad:
    k=(b[0],b[2])
    if seen[k]<2: print(b)
    seen[k]+=1
