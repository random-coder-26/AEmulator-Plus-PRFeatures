#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef uint32_t U;
typedef unsigned char B;
static U ram[100];
#define PTR(p) ((B*)ram+(p))
#define WORD(p) ram[(p)/4]
static int readable(U p,U n) { return p && p<sizeof ram && n<=sizeof ram-p; }
#define writable readable
#include "trace_provider.h"

int main(void) {
    U a[16]={15,32,160,32,[13]=8};
    WORD(8)=159; WORD(12)=16;
    assert(trace_provider_call("NtTraceControl",a) && a[0]==0xc0000004);
    WORD(8)=160;
    for (U i=0;i<256;i++) {
        a[0]=15;
        memset(PTR(32),0x33,160);
        assert(trace_provider_call("NtTraceControl",a) && !a[0]);
        assert(WORD(16)==160 && WORD(56)==0xe800+4*i && WORD(32)==0x33333333);
        for (U k=72;k<192;k++) assert(!*PTR(k));
    }
    a[0]=15;
    assert(trace_provider_call("NtTraceControl",a) && a[0]==0xc000009a);
    a[0]=0xe804;
    assert(trace_provider_call("NtClose",a) && !a[0]);
    a[0]=0xe804;
    assert(trace_provider_call("NtClose",a) && a[0]==0xc0000008);
    a[0]=15;
    assert(trace_provider_call("NtTraceControl",a) && !a[0] && WORD(56)==0xe804);
    a[0]=15; a[3]=399;
    assert(trace_provider_call("NtTraceControl",a) && a[0]==0xc0000005);
    return 0;
}
