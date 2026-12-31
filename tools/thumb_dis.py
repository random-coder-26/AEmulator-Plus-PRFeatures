import sys,struct
from capstone import *
name,start,length=sys.argv[1],int(sys.argv[2],16),int(sys.argv[3],16)
d=open(name,'rb').read()
pe=struct.unpack_from('<I',d,60)[0]
off=pe+24+struct.unpack_from('<H',d,pe+20)[0]
t=struct.unpack_from('<IIII',d,off+8)
base=struct.unpack_from('<I',d,pe+24+28)[0]
md=Cs(CS_ARCH_ARM,CS_MODE_THUMB)
o=t[3]+(start-base)-t[1]
for i in md.disasm(d[o:o+length],start): print(hex(i.address),i.mnemonic,i.op_str)
