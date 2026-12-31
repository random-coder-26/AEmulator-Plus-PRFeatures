#undef NDEBUG
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
typedef uint32_t U;
typedef uint8_t B;
#define TEB 0
static U mem[1024],signaled;
#define PTR(x) ((B*)mem+(x))
#define WORD(x) mem[(x)/4]
static U u32(const B *p) { U n; memcpy(&n,p,4); return n; }
static U u16(const B *p) {return p[0]|p[1]<<8;}
static int readable(U p,U n) { return p && p<sizeof mem && n<=sizeof mem-p; }
#define writable readable
static int guest_name(U ptr, char *path) { strcpy(path,"\\Device\\Afd\\Endpoint"); return 1; }
static void sy_signal(U h) {signaled=h;}
static int sy_get(U h) {return h==44;}
#include "afd.h"
static U ioctl_call(U code,U in,U len,U out,U cap) {
    U a[16]={AFD_HANDLE,45,[13]=256};
    U stack[]={320,code,in,len,out,cap};
    memcpy(PTR(256),stack,sizeof stack);
    assert(afd_call("NtDeviceIoControlFile",a));
    return a[0];
}
int main(void) {
    B *ea=PTR(512);
    ea[5]=15; ea[6]=30; memcpy(ea+8,"AfdOpenPacketXX",16);
    ea[32]=2; ea[36]=1; ea[40]=6;
    for (U n=0;n<54;n++) assert(!afd_open_packet(ea,n));
    assert(afd_open_packet(ea,57));
    ea[40]=17; assert(!afd_open_packet(ea,57)); ea[40]=6;
    U a[16]={128,0,64,320,[13]=256};
    WORD(276)=512; WORD(280)=57;
    assert(afd_call("NtCreateFile",a) && !a[0] && WORD(128)==AFD_HANDLE);
    WORD(800)=2; WORD(1024)=99;
    assert(ioctl_call(0x120b3,800,2,1024,3)==0xc0000023 && WORD(1024)==99);
    assert(!ioctl_call(0x120b3,800,2,1024,4) && !WORD(1024) && WORD(324)==4);
    WORD(800)=7;
    assert(!ioctl_call(0x1207b,800,16,800,16) && WORD(808)==65536 && signaled==44);
    assert(!ioctl_call(0x12047,800,164,920,16));
    assert(ioctl_call(0x12043,0,0,1024,163)==0xc0000023);
    assert(!ioctl_call(0x12043,0,0,1024,164) && !memcmp(PTR(800),PTR(1024),164));
    assert(ioctl_call(0x12047,800,164,960,16)==0xc00000bb);
    assert(ioctl_call(0x12047,4000,164,4020,16)==0xc0000005);
    a[0]=AFD_HANDLE; a[1]=4; a[2]=300; a[3]=2; *PTR(301)=1;
    assert(afd_call("NtSetInformationObject",a) && !a[0]);
    a[0]=AFD_HANDLE;
    assert(afd_call("NtClose",a) && a[0]==0xc0000235);
    a[0]=AFD_HANDLE; *PTR(301)=0;
    assert(afd_call("NtSetInformationObject",a) && !a[0]);
    a[0]=AFD_HANDLE;
    assert(afd_call("NtClose",a) && !a[0] && !endpoints[0].open);
}

