/* Return only the DACL of a persisted REGF key. The SK cell and descriptor
 * are untrusted byte ranges. Do not copy owner, group or audit information. */
static U persisted_dacl(const B *h,U size,U off,const B **acl,U *length,U *control) {
    const U bad=0xc0000079;
    if ((off&7) || off>size || size-off<44) return bad;
    const B *cell=h+off,*sk=cell+4,*sd=sk+20;
    U total=0-u32(cell),bytes=u32(sk+16);
    if (total<44 || total>size-off || sk[0]!='s' || sk[1]!='k' || bytes<20 ||
        bytes>total-24 || sd[0]!=1 || !(u16(sd+2)&0x8000)) return bad;
    *control=u16(sd+2)&0x950c; // self-relative and DACL flags only
    *acl=NULL; *length=0;
    U d=u32(sd+16);
    if (!(*control&4) || !d) return 0;
    if ((d&3) || d<20 || d>bytes-8) return bad;
    const B *p=sd+d;
    U len=u16(p+2),count=u16(p+4),pos=8;
    if (len<8 || len>bytes-d || (p[0]!=2 && p[0]!=4)) return bad;
    for (U i=0;i<count;i++) {
        if (pos>len-4) return bad;
        U n=u16(p+pos+2);
        if (n<4 || (n&3) || n>len-pos) return bad;
        pos+=n;
    }
    *acl=p; *length=len;
    return 0;
}
