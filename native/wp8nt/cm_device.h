/* Guest configuration manager endpoint. No host device access. */
#include "qmi_offline.h"
static int cm_device_call(const char *n,U *a) {
    static B handles[32];
    static QmiReply replies[32];
    static U reports[32];
    static B mux_config[32][140];
    static U notify_io[32],notify_event[32];
    static U pending[32],events[32],client[32];
    static struct GuestState *registrations[32];
    static U masks[32],mux_filter[32],announcement,dispatcher;
    static const U queue_class[]={0x47ca0628,0x4be171c1,0x3250fb8f,0x27adfe01};
    static const U mux_class[]={0x2b70cd07,0x465baed0,0xc32208a8,0x304a91cc};
    static const U arrival[]={0xcb3a4004,0x11d046f0,0x60008fb0,0x3f051397};
    static const char mux_path[]="\\\\?\\ROOT#CELLMUX#0000#{2b70cd07-aed0-465b-a808-22c3cc914a30}";
    static const char queue_path[]="\\\\?\\ROOT#TELEPHONYQUEUE#0000#{47ca0628-71c1-4be1-8ffb-503201fead27}";
    static U waiting_buffer;
    const U record_bytes=(52+sizeof queue_path*2+3)&~3u;
    if (dispatcher && current==dispatcher && !strcmp(n,"NtWaitForWnfNotifications")) {
        if (!announcement) {
            if (a[1]<68 || !writable(a[0],68)) { a[0]=0xc0000023; return 1; }
            waiting_buffer=a[0];
            threads[current].state=WAIT_WNF;
            a[0]=0; return 1;
        }
        U k=announcement-1,p=a[0];
        if (a[1]<68 || !writable(p,68) || !registrations[k]) { a[0]=0xc000000d; return 1; }
        memset(PTR(p),0,68);
        WORD(p)=1;
        memcpy(PTR(p+8),&registrations[k]->name,8);
        WORD(p+16)=registrations[k]->stamp;
        WORD(p+36)=4; WORD(p+40)=1; WORD(p+60)=56;
        WORD(p+64)=4+record_bytes;
        announcement=0;
        fprintf(stderr,"P%u WNF delivered interface arrival\n",generic_pid);
        a[0]=0; return 1;
    }
    if ((!strcmp(n,"NtSubscribeWnfStateChange") || !strcmp(n,"NtUnsubscribeWnfStateChange")) && readable(a[0],8)) {
        uint64_t id=u64(PTR(a[0]));
        for (U i=0;i<32;i++) if (registrations[i] && registrations[i]->name==id) {
            masks[i]=n[2]=='S'?a[2]:0;
            fprintf(stderr,"P%u CM notification %u mask=%x\n",generic_pid,i,masks[i]);
            a[0]=0; return 1;
        }
        return 0;
    }
    U slot=(a[0]-0xec00)/4;
    if (!strcmp(n,"NtCreateFile") && readable(a[2],24) && readable(a[13],20) && WORD(a[13]+12)==1) {
        char path[512];
        if (!guest_name(WORD(a[2]+8),path)) return 0;
        int notify=!strcasecmp(path,"\\Device\\DeviceApi\\CMNotify");
        int bus=!strcasecmp(path,"\\??\\UserModeInterconnectBus");
        int ipc=!strcasecmp(path,"\\??\\IPC");
        int qmux=!strcasecmp(path,"\\??\\QMUX\\QmuxDevice");
        int mux=!strcasecmp(path,"\\??\\ModemMuxDevice") || (strlen(path)>=4 && !strcasecmp(path+4,mux_path+4));
        if (!mux && !ipc && !qmux && !notify && !bus && strcasecmp(path,"\\Device\\DeviceApi\\CMApi")) return 0;
        if (!writable(a[0],4) || !writable(a[3],8)) { a[0]=0xc0000005; return 1; }
        for (slot=0;slot<32 && handles[slot];slot++);
        if (slot==32) { a[0]=0xc000009a; return 1; }
        handles[slot]=mux?6:qmux?5:ipc?4:bus?3:notify?2:1;
        WORD(a[0])=0xec00+4*slot;
        WORD(a[3])=0; WORD(a[3]+4)=1;
        a[0]=0; return 1;
    }
    if (slot>=32 || (a[0]&3) || !handles[slot]) return 0;
    if (!strcmp(n,"NtClose")) {
        if (registrations[slot]) {
            reg_lock();
            memset(registrations[slot],0,sizeof *registrations[slot]);
            reg_unlock();
            registrations[slot]=NULL;
        }
        if (notify_io[slot]) {
            if (writable(notify_io[slot],8)) { WORD(notify_io[slot])=0xc0000120; WORD(notify_io[slot]+4)=0; }
            if (notify_event[slot]) sy_signal(notify_event[slot]&~1u);
            notify_io[slot]=notify_event[slot]=0;
        }
        if (pending[slot]) {
            if (writable(pending[slot],8)) { WORD(pending[slot])=0xc0000120; WORD(pending[slot]+4)=0; }
            if (events[slot]) sy_signal(events[slot]&~1u);
        }
        mux_filter[slot]=0;
        memset(mux_config[slot],0,140);
        reports[slot]=0;
        replies[slot]=(QmiReply){0};
        pending[slot]=events[slot]=client[slot]=0;
        handles[slot]=0; masks[slot]=0; a[0]=0; return 1;
    }
    if (handles[slot]==5 && !strcmp(n,"NtWriteFile") && readable(a[13],12)) {
        U io=WORD(a[13]),p=WORD(a[13]+4),len=WORD(a[13]+8);
        if (!writable(io,8) || !readable(p,len)) { a[0]=0xc0000005; return 1; }
        QmiReply *r=replies+slot;
        if (r->length) { a[0]=0xc000009e; return 1; }
        U size=qmi_reply(client[slot],PTR(p),len,r->data,&reports[slot]);
        if (!size) { WORD(io)=a[0]=0xc000000d; WORD(io+4)=0; return 1; }
        fprintf(stderr,"offline QMI service=%x message=%x result=%u\n",client[slot],u16(PTR(p+3)),r->data[10]);
        r->length=size;
        if (!dispatcher && client[slot]==2 && u16(PTR(p+3))==0x20 && nth<MAX_THREADS) {
            for (U i=0;i<32;i++) if (mux_filter[i]==1 && registrations[i] && (masks[i]&1)) {
                reg_lock();
                registrations[i]->stamp++;
                registrations[i]->len=4;
                U bytes=4+record_bytes;
                memcpy(registrations[i]->data,&bytes,4);
                reg_unlock();
                announcement=i+1;
                dispatcher=spawn_thread(lookup("RtlpWnfNotificationThread"),0x1400,0x40000,0x8000,0);
                break;
            }
        }
        if (pending[slot]) {
            if (writable(pending[slot],8) && writable(r->addr,size) && r->capacity>=size) {
                memcpy(PTR(r->addr),r->data,size);
                WORD(pending[slot])=0; WORD(pending[slot]+4)=size;
                r->length=0;
            } else if (writable(pending[slot],8)) WORD(pending[slot])=0xc0000023;
            sy_signal(events[slot]&~1u);
            pending[slot]=events[slot]=0;
        }
        WORD(io)=0; WORD(io+4)=len;
        if (a[1]) sy_signal(a[1]&~1u);
        a[0]=0; return 1;
    }
    if (handles[slot]==5 && !strcmp(n,"NtReadFile") && a[1] && !a[2] && readable(a[13],12)) {
        U io=WORD(a[13]);
        if (!writable(io,8) || !writable(WORD(a[13]+4),WORD(a[13]+8))) { a[0]=0xc0000005; return 1; }
        if (pending[slot]) { a[0]=0xc000009e; return 1; }
        QmiReply *r=replies+slot;
        r->addr=WORD(a[13]+4); r->capacity=WORD(a[13]+8);
        if (r->length) {
            if (r->capacity<r->length) { a[0]=0xc0000023; return 1; }
            memcpy(PTR(r->addr),r->data,r->length);
            WORD(io)=0; WORD(io+4)=r->length; r->length=0;
            sy_signal(a[1]&~1u);
            a[0]=0; return 1;
        }
        SyObject *event=sy_get(a[1]&~1u);
        if (!event || event->type>SY_SYNC) { a[0]=0xc0000008; return 1; }
        sy_lock(); event->count=0; sy_unlock();
        pending[slot]=io; events[slot]=a[1];
        WORD(io)=a[0]=0x103; WORD(io+4)=0; return 1;
    }
    if (!strcmp(n,"NtDeviceIoControlFile") && readable(a[13],24)) {
        U sp=a[13],io=WORD(sp);
        if (!writable(io,8)) { a[0]=0xc0000005; return 1; }
        fprintf(stderr,"P%u CM ioctl %08x in=%x out=%x\n",generic_pid,WORD(sp+4),WORD(sp+12),WORD(sp+20));
        if (handles[slot]==5 && WORD(sp+4)==0x12418 && WORD(sp+12)==8 && WORD(sp+20)==4) {
            U in=WORD(sp+8),out=WORD(sp+16);
            if (!readable(in,8) || !writable(out,4)) { a[0]=0xc0000005; return 1; }
            fprintf(stderr,"guest QMUX request %x %x\n",WORD(in),WORD(in+4));
            if (WORD(in)>0 && WORD(in)<=0x30 && !WORD(in+4)) {
                WORD(out)=1;
                WORD(io)=0; WORD(io+4)=4;
                if (a[1]) sy_signal(a[1]&~1u);
                a[0]=0; return 1;
            }
        }
        if (handles[slot]==5 && WORD(sp+4)==0x12410 && WORD(sp+12)==4 && WORD(sp+20)==1) {
            U in=WORD(sp+8),out=WORD(sp+16);
            if (!readable(in,4) || !writable(out,1)) { a[0]=0xc0000005; return 1; }
            client[slot]=WORD(in);
            *PTR(out)=(B)(slot+1);
            WORD(io)=0; WORD(io+4)=1;
            if (a[1]) sy_signal(a[1]&~1u);
            a[0]=0; return 1;
        }
        if (handles[slot]==5 && WORD(sp+4)==0x12430 && !WORD(sp+12) && WORD(sp+20)==8) {
            U out=WORD(sp+16);
            if (!writable(out,8)) { a[0]=0xc0000005; return 1; }
            if (notify_io[slot]) { a[0]=0xc000009e; return 1; }
            SyObject *event=sy_get(a[1]&~1u);
            if (!event || event->type>SY_SYNC) { a[0]=0xc0000008; return 1; }
            sy_lock(); event->count=0; sy_unlock();
            notify_io[slot]=io; notify_event[slot]=a[1];
            WORD(io)=a[0]=0x103; WORD(io+4)=0; return 1;
        }
        if (handles[slot]==6 && WORD(sp+4)==0x716d8004 && WORD(sp+12)==140 && !WORD(sp+20)) {
            U p=WORD(sp+8);
            if (!readable(p,140)) { a[0]=0xc0000005; return 1; }
            if (WORD(p)!=1) { a[0]=0xc000000d; return 1; }
            memcpy(mux_config[slot],PTR(p),140);
            for (U j=0;j<32;j++) if (mux_filter[j]==2 && registrations[j] && (masks[j]&1)) {
                reg_lock();
                registrations[j]->stamp++;
                registrations[j]->len=4;
                U bytes=4+record_bytes;
                memcpy(registrations[j]->data,&bytes,4);
                reg_unlock();
                announcement=j+1;
                if (dispatcher && threads[dispatcher].state==WAIT_WNF && waiting_buffer) {
                    U old=current,args[16]={waiting_buffer,68};
                    current=dispatcher;
                    cm_device_call("NtWaitForWnfNotifications",args);
                    threads[dispatcher].cpu.r[0]=args[0];
                    threads[dispatcher].state=RUNNING;
                    current=old;
                    waiting_buffer=0;
                }
                break;
            }
            fprintf(stderr,"P%u attached guest modem mux\n",generic_pid);
            WORD(io)=0; WORD(io+4)=0; a[0]=0; return 1;
        }
        if (handles[slot]>=4) {
            U in=WORD(sp+8),len=WORD(sp+12);
            fprintf(stderr,"offline transport %u ioctl %08x in=%u out=%u command=%x\n",
                handles[slot],WORD(sp+4),len,WORD(sp+20),len>=4 && readable(in,4)?WORD(in):0);
            WORD(io+4)=0;
            WORD(io)=a[0]=0xc000009d; /* STATUS_DEVICE_NOT_CONNECTED */
            return 1;
        }
        if (handles[slot]==3 && WORD(sp+4)==0x6a8004 && WORD(sp+12)==0x188 && WORD(sp+20)==24) {
            /* Local RIL interconnect, no external modem. Two empty queues
             * and a pair of notification events. Leave the peer offline. */
            U in=WORD(sp+8),out=WORD(sp+16);
            if (!readable(in,0x188) || !writable(out,24)) { a[0]=0xc0000005; return 1; }
            U tx=WORD(in),rx=WORD(in+4);
            if (!tx || !rx || tx>65536 || rx>65536) { a[0]=0xc000000d; return 1; }
            U len=(64+tx+rx+4095)&~4095u,base=next_vm;
            if (nregions>=256 || len>VM_END-base) { a[0]=0xc0000017; return 1; }
            next_vm=(base+len+65535)&~65535u;
            map(base,len);
            regions[nregions++]=(Region){base,len};
            memset(committed+((base-VM_START)>>12),4,len>>12);
            WORD(base)=64; WORD(base+4)=tx; WORD(base+8)=64+tx; WORD(base+12)=rx;
            U first,second;
            sy_object("",SY_SYNC,1,0,&first);
            sy_object("",SY_SYNC,1,0,&second);
            U reply[6]={slot+1,base,sy_handle(first),0,sy_handle(second),0};
            memcpy(PTR(out),reply,sizeof reply);
            WORD(io)=0; WORD(io+4)=24; a[0]=0; return 1;
        }
        if (handles[slot]==2 && mux_filter[slot] && WORD(sp+4)==0x470804 && !WORD(sp+12)) {
            U out=WORD(sp+16);
            if (WORD(sp+20)<4+record_bytes || !writable(out,4+record_bytes)) { a[0]=0xc0000023; return 1; }
            memset(PTR(out),0,4+record_bytes);
            WORD(out)=1; WORD(out+4)=record_bytes;
            memcpy(PTR(out+16),arrival,16);
            const char *name=mux_filter[slot]==1?mux_path:queue_path;
            memcpy(PTR(out+40),mux_filter[slot]==1?mux_class:queue_class,16);
            for (U j=0;name[j];j++) PTR(out+56)[j*2]=name[j];
            WORD(io)=0; WORD(io+4)=4+record_bytes; a[0]=0; return 1;
        }
        if (handles[slot]==2 && WORD(sp+4)==0x470800 && WORD(sp+12)==0x3a8 && WORD(sp+20)==8) {
            U input=WORD(sp+8),out=WORD(sp+16);
            if (!readable(input,0x3a8) || !writable(out,8)) { a[0]=0xc0000005; return 1; }
            mux_filter[slot]=!memcmp(PTR(input+0x218),mux_class,16)?1:
                             !memcmp(PTR(input+0x218),queue_class,16)?2:0;
            if (getenv("WP8_CM")) {
                for (U j=0x200;j<0x3a0;j+=16) if (WORD(input+j) || WORD(input+j+4) || WORD(input+j+8) || WORD(input+j+12))
                    fprintf(stderr,"CM filter P%u %u %08x %08x %08x %08x\n",generic_pid,j,WORD(input+j),WORD(input+j+4),WORD(input+j+8),WORD(input+j+12));
            }
            if (registrations[slot]) { a[0]=0xc000000d; return 1; }
            reg_lock();
            registrations[slot]=new_state(4096);
            reg_unlock();
            if (!registrations[slot]) { a[0]=0xc000009a; return 1; }
            memcpy(PTR(out),&registrations[slot]->name,8);
            WORD(io)=0; WORD(io+4)=8; a[0]=0; return 1;
        }
        if (handles[slot]==1 && WORD(sp+4)==0x470807 && WORD(sp+12)>=0x24 && WORD(sp+20)>=16) {
            U input=WORD(sp+8),out=WORD(sp+16),out_len=WORD(sp+20);
            if (!readable(input,0x24) || !writable(out,out_len)) { a[0]=0xc0000005; return 1; }
            static const B disp_adapter[16]={0x1d,0x20,0x45,0x5b,0xf2,0xf2,0x3b,0x4f,0x85,0xbb,0x30,0xff,0x1f,0x95,0x35,0x99};
            static const B disp_arrival[16]={0x80,0x51,0xa0,0x1c,0x99,0xa6,0x0a,0x45,0x9a,0x0c,0xde,0x4f,0xbe,0x3d,0xdd,0x89};
            const B *g=PTR(input+8);
            fprintf(stderr,"P%u CM interface list guid=%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x out=%x\n",
                generic_pid,u32(g),u16(g+4),u16(g+6),g[8],g[9],g[10],g[11],g[12],g[13],g[14],g[15],out_len);
            const char *iface=NULL;
            if (!memcmp(g,disp_adapter,16)) iface="\\\\?\\ROOT#DISPLAY#0000#{5b45201d-f2f2-4f3b-85bb-30ff1f953599}";
            else if (!memcmp(g,disp_arrival,16)) iface="\\\\?\\ROOT#DISPLAY#0000#{1ca05180-a699-450a-9a0c-de4fbe3ddd89}";
            U bytes=iface?(2*((U)strlen(iface)+2)):4;
            memset(PTR(out),0,out_len);
            WORD(out)=0x14; WORD(out+8)=bytes;
            if (out_len>=0x14+bytes) {
                WORD(out+4)=0;
                if (iface) for (U j=0;iface[j];j++) PTR(out+0x14)[2*j]=(B)iface[j];
                WORD(io)=0; WORD(io+4)=0x14+bytes;
            } else {
                WORD(out+4)=0xc0000023;
                WORD(io)=0; WORD(io+4)=out_len<0x14?out_len:0x14;
            }
            a[0]=0; return 1;
        }
        WORD(io+4)=0;
        WORD(io)=a[0]=0xc0000010;
        return 1;
    }
    return 0;
}
