"""Thumb-2 disassembler for PE32 ARMNT: dis.py file.dll ADDR LEN   (ADDR is a VA; also prints imports names near)"""
import sys, pefile
from capstone import *
f, a, n = sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3], 16)
pe = pefile.PE(f, fast_load=False)
base = pe.OPTIONAL_HEADER.ImageBase
imps = {}
if hasattr(pe, 'DIRECTORY_ENTRY_IMPORT'):
    for d in pe.DIRECTORY_ENTRY_IMPORT:
        for i in d.imports:
            imps[i.address] = f"{d.dll.decode()}!{i.name.decode() if i.name else i.ordinal}"
rva = (a & ~1) - base
data = pe.get_data(rva, n)
md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
md.detail = False
for i in md.disasm(data, a & ~1):
    s = f"{i.address:08x}  {i.mnemonic} {i.op_str}"
    print(s)
