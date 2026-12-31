/* Isolated guest AFD endpoints. Handles never refer to host sockets. */
#define AFD_HANDLE 0x18000u
typedef struct { U open,owner,context_len,offset,window[2]; B context[512],flags[2]; } GuestEndpoint;
static GuestEndpoint endpoints[32];
static int afd_open_packet(const B *ea,U size) {
    return size>=48 && !u32(ea) && ea[5]==15 && u16(ea+6)>=24 &&
           u16(ea+6)<=size-24 && !memcmp(ea+8,"AfdOpenPacketXX",16) &&
           !u32(ea+24) && !u32(ea+28) && u32(ea+32)==2 && u32(ea+36)==1 &&
           u32(ea+40)==6 && !u32(ea+44);
}
static int afd_call(const char *n,U *a) {
    U sp=a[13];
    if (!strcmp(n,"NtCreateFile") && readable(a[2],24) && readable(sp,28)) {
        char path[512];
        if (WORD(a[2]+4) || !guest_name(WORD(a[2]+8),path)) return 0;
        if (!strcasecmp(path,"\\??\\WFPDev") || !strcasecmp(path,"\\??\\NDIS") || !strcasecmp(path,"\\??\\REMOTEAT\\REMOTEATDevice")) {
            // No WFP driver, network adapter or serial modem attached.
            fprintf(stderr,"P%u absent virtual device %s\n",WORD(TEB+32),path);
            a[0]=0xc000000e; return 1;
        }
        if (strcasecmp(path,"\\Device\\Afd\\Endpoint")) return 0;
        U ea=WORD(sp+20),bytes=WORD(sp+24);
        if (bytes>512 || !readable(ea,bytes) || !afd_open_packet(PTR(ea),bytes)) return 0;
        if (!writable(a[0],4) || !writable(a[3],8)) { a[0]=0xc0000005; return 1; }
        for (U i=0;i<32;i++) if (!endpoints[i].open) {
            endpoints[i]=(GuestEndpoint){.open=1,.owner=WORD(TEB+32),.window={65536,65536},.flags={!!(WORD(a[2]+12)&2),0}};
            WORD(a[0])=AFD_HANDLE+4*i;
            WORD(a[3])=0; WORD(a[3]+4)=2;
            fprintf(stderr,"P%u AFD TCP endpoint %x\n",WORD(TEB+32),WORD(a[0]));
            a[0]=0; return 1;
        }
        a[0]=0xc000009a; return 1;
    }
    U i=(a[0]-AFD_HANDLE)/4;
    if ((a[0]&3) || i>=32 || !endpoints[i].open) return 0;
    GuestEndpoint *e=endpoints+i;
    if (!strcmp(n,"NtClose")) {
        if (e->flags[1]) { a[0]=0xc0000235; return 1; }
        fprintf(stderr,"P%u AFD close saved=%u\n",e->owner,e->context_len);
        memset(e,0,sizeof *e); a[0]=0; return 1;
    }
    if (a[1]==4 && (!strcmp(n,"NtQueryObject") || !strcmp(n,"NtSetInformationObject"))) {
        if (a[3]!=2) { a[0]=0xc0000004; return 1; }
        if (!strcmp(n,"NtQueryObject")) {
            if (!writable(a[2],2) || !readable(sp,4) || (WORD(sp) && !writable(WORD(sp),4))) {
                a[0]=0xc0000005; return 1;
            }
            memcpy(PTR(a[2]),e->flags,2);
            if (WORD(sp)) WORD(WORD(sp))=2;
        } else {
            if (!readable(a[2],2)) { a[0]=0xc0000005; return 1; }
            e->flags[0]=!!*PTR(a[2]); e->flags[1]=!!*PTR(a[2]+1);
        }
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtDeviceIoControlFile") && readable(sp,24)) {
        U code=WORD(sp+4),in=WORD(sp+8),len=WORD(sp+12);
        fprintf(stderr,"P%u AFD ioctl=%x in=%u out=%u event=%x apc=%x\n",e->owner,code,len,WORD(sp+20),a[1],a[2]);
        U io=WORD(sp),out=WORD(sp+16),cap=WORD(sp+20),used=0,status=0;
        if (a[2]) return 0;
        if ((a[1]&~1u) && !sy_get(a[1]&~1u)) { a[0]=0xc0000008; return 1; }
        if (!writable(io,8) || (len && !readable(in,len)) || (cap && !writable(out,cap))) {
            a[0]=0xc0000005; return 1;
        }
        if (code==0x1207b && len==16 && cap==16 && (WORD(in)==6 || WORD(in)==7)) {
            U idx=WORD(in)-6;
            U info[]={6+idx,0,e->window[idx],0};
            memcpy(PTR(out),info,16); used=16;
        } else if (code==0x120b3 && len==2) {
            if (cap<4) status=0xc0000023;
            else { WORD(out)=0; used=4; }
        } else if (code==0x12047 && len && len<=sizeof e->context && cap==16 && len>=16 && out-in<=len-16) {
            e->context_len=len; e->offset=out-in;
            memcpy(e->context,PTR(in),len);
        } else if (code==0x12043 && e->context_len) {
            if (cap<e->context_len) status=0xc0000023;
            else { used=e->context_len; memcpy(PTR(out),e->context,used); }
        } else {
            status=0xc00000bb; // no provider for transport-specific extensions
            if (code==0x120bf && len==24 && WORD(in)==3) {
                U bytes=WORD(in+20);
                if (bytes && !readable(WORD(in+16),bytes)) status=0xc0000005;
                fprintf(stderr,"P%u offline AFD transport option=%x size=%u status=%x\n",
                        e->owner,WORD(in+8),bytes,status);
            } else fprintf(stderr,"P%u offline AFD unsupported ioctl=%x\n",e->owner,code);
        }
        WORD(io)=status; WORD(io+4)=used;
        if (a[1]&~1u) sy_signal(a[1]&~1u);
        a[0]=status; return 1;
    }
    return 0;
}

