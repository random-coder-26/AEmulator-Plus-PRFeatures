#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
typedef uint32_t U;
static U mem[128];
#define WORD(x) mem[(x)/4]
#define PTR(x) ((unsigned char *)mem+(x))
static int writable(U p,U n) {return p && p<sizeof mem && n<=sizeof mem-p;}
#define readable writable
#include "topology.h"
#define MOBILEUI_PID 252
static U generic_pid=MOBILEUI_PID;
static struct {U launch_ui;} ui={1},*session=&ui;
typedef struct {U type,count;} SyObject;
enum {SY_NOTIFY,SY_SYNC};
static SyObject event={SY_SYNC,1};
static SyObject *sy_get(U h){return h==80?&event:NULL;}
static void sy_lock(void){}
static void sy_unlock(void){}
static void sy_signal(U h){assert(h==80);event.count=1;}
static int guest_name(U addr,char *path){
    if (addr!=16) return 0;
    strcpy(path,"\\Device\\TouchClass0");
    return 1;
}
#include "class_input.h"
int main(void) {
    WORD(8)=0xdeadbeef;
    assert(topology_query(4,0,0,4)==0xc0000004 && WORD(4)==76);
    assert(topology_query(4,8,75,4)==0xc0000004 && WORD(8)==0xdeadbeef);
    assert(!topology_query(4,8,76,4) && WORD(8)==4 && WORD(12)==76);
    assert(WORD(16)==0x10001 && WORD(40)==0x101 && WORD(80)==1);
    assert(!topology_query(1,8,44,4) && WORD(4)==44 && WORD(40)==1);
    assert(topology_query(4,480,76,4)==0xc0000005);
    assert(topology_query(9,8,76,4)==0xc000000d);
    U a[16]={4,1,16,48};
    WORD(24)=16;
    assert(class_input_call("NtCreateFile",a) && !a[0]);
    U h=WORD(4);
    assert(h==CLASS_BASE && WORD(52)==1);
    a[0]=h; a[1]=80; a[2]=0; a[13]=100;
    WORD(100)=120; WORD(104)=200; WORD(108)=140;
    assert(class_input_call("NtReadFile",a) && a[0]==0x103 && !event.count);
    a[0]=h; a[1]=128; a[2]=152;
    assert(class_input_call("NtCancelIoFileEx",a) && a[0]==0xc0000225 && !event.count);
    a[0]=h; a[1]=120;
    assert(class_input_call("NtCancelIoFileEx",a) && !a[0] && event.count && WORD(120)==0xc0000120);
    for (U j=0;j<3;j++) {
        a[0]=h; a[1]=80; a[2]=0;
        assert(class_input_call("NtReadFile",a) && a[0]==0x103 && !event.count);
        assert(!touch_deliver('D',768,0,0) && !event.count);
        if (!j) assert(!touch_deliver('U',42,51,0));
        assert(touch_deliver("DMU"[j],42+j,51,100000000));
        assert(event.count && !WORD(120) && WORD(124)==32 && WORD(200)==32);
        assert(WORD(216)==1 && WORD(220)==(1u|(1u<<(16+j))));
        assert(WORD(224)==(42+j+(51u<<16)));
        assert(!touch_deliver('D',42,51,0));
    }
    a[0]=h;
    assert(class_input_call("NtClose",a) && !a[0]);
    a[0]=h;
    assert(!class_input_call("NtClose",a));
    return 0;
}
