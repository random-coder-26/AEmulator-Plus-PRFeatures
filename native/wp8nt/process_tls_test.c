#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint32_t U;
enum { MAX_THREADS=4, FINISHED=3 };
static U mem[1024],nth=3,generic_pid=316;
static struct { U teb,state; } threads[MAX_THREADS]={{256,0},{512,FINISHED},{768,0}};
#define PTR(a) ((unsigned char*)mem+(a))
#define WORD(a) mem[(a)/4]
static int writable(U a,U n) { return a>=64 && a<sizeof mem && n<=sizeof mem-a; }
#define readable writable
#include "process_tls.h"
int main(void) {
    U b=64;
    WORD(256+36)=10; WORD(768+36)=20;
    WORD(b+4)=1; WORD(b+8)=3;
    WORD(b+20)=1024; WORD(b+32)=2048; WORD(b+40)=9;
    assert(process_tls(b,16)==0xc000000d);
    assert(!process_tls(b,52));
    assert(WORD(300)==1024 && WORD(812)==2048 && !WORD(556));
    assert(WORD(b+24)==10 && WORD(b+36)==20 && !WORD(b+40));
    WORD(b+4)=0; WORD(b+12)=1; WORD(1028)=123;
    WORD(b+20)=800; WORD(b+32)=900;
    assert(!process_tls(b,52));
    assert(WORD(1028)==800 && WORD(2052)==900 && WORD(b+20)==123);
    WORD(b+4)=1; WORD(b+12)=2; WORD(b+20)=3072; WORD(b+32)=4092;
    assert(process_tls(b,52)==0xc0000005 && WORD(300)==1024 && !WORD(3076));
    WORD(b+32)=3584;
    assert(!process_tls(b,52));
    assert(WORD(3076)==800 && WORD(3588)==900 && WORD(b+20)==1024);
    return 0;
}
