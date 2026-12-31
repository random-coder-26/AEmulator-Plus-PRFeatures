#undef NDEBUG
#include <sys/mman.h>
#include <string.h>
#include <stdint.h>
#include <assert.h>
typedef uint32_t U;
typedef uint8_t B;
static U mem[1024];
#define PTR(x) ((B *)(uintptr_t)(x))
#define WORD(x) mem[(x)/4]
static int readable(U p,U n) { return p && p<sizeof mem && n<=sizeof mem-p; }
#define writable readable
#include "alpc_views.h"
int main(void) {
    U port=0x9000,other=port+4;
    U a[16]={port,0x40000,0,14752,[13]=16};
    WORD(16)=64; WORD(20)=68;
    assert(!av_op("NtAlpcCreatePortSection",a));
    assert(WORD(68)==16384);
    a[1]=0; a[2]=128; WORD(132)=WORD(64);
    WORD(140)=14744;
    a[0]=other;
    assert(av_op("NtAlpcCreateSectionView",a)==0xc0000008);
    a[0]=port;
    assert(!av_op("NtAlpcCreateSectionView",a));
    U base=WORD(136);
    assert(av_access(base,14744) && !av_access(base+1,14744));
    assert(!av_access(base-1,1) && !av_access(base,0));
    memset(PTR(base),0x39,14744);
    assert(av_receive(other,256,PTR(base),14744)==0xc0000023);
    WORD(256)=0xc0000000;
    assert(!av_receive(other,256,PTR(base),14744));
    U dest=WORD(284);
    assert(dest!=base && WORD(288)==14744 && av_access(dest,14744));
    assert(!memcmp(PTR(base),PTR(dest),14744));
    *PTR(base)=0;
    assert(*PTR(dest)==0x39);
    a[2]=dest;
    assert(av_op("NtAlpcDeleteSectionView",a));
    a[0]=other;
    assert(!av_op("NtAlpcDeleteSectionView",a) && !av_access(dest,1));
    av_close(port);
    assert(!av_access(base,1));
    assert(av_alloc(port,65537)==AV_MAX);
    for (U i=0;i<AV_MAX;i++) assert(av_alloc(port,65536)==i);
    assert(av_alloc(port,4096)==AV_MAX);
    av_close(port);
}
