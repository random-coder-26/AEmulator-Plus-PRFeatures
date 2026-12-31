#undef NDEBUG
#include <assert.h>
#include <string.h>
#include <stdint.h>
typedef uint8_t B;
typedef uint32_t U;
static U u32(const B *p) { U n; memcpy(&n,p,4); return n; }
static U u16(const B *p) { return p[0]|p[1]<<8; }
#include "key_dacl.h"
int main(void) {
    B b[96]={0},*sd=b+24,*a=sd+20;
    U total=0-sizeof b;
    memcpy(b,&total,4); b[4]='s'; b[5]='k'; b[20]=48;
    sd[0]=1; sd[2]=0x14; sd[3]=0x80; sd[16]=20;
    a[0]=2; a[2]=28; a[4]=1; a[10]=20;
    const B *out=NULL; U len=0,ctrl=0;
    assert(!persisted_dacl(b,sizeof b,0,&out,&len,&ctrl));
    assert(out==a && len==28 && ctrl==0x8004);
    for (U n=0;n<sizeof b;n++) assert(persisted_dacl(b,n,0,&out,&len,&ctrl));
    assert(persisted_dacl(b,sizeof b,~0u,&out,&len,&ctrl));
    a[10]=24;
    assert(persisted_dacl(b,sizeof b,0,&out,&len,&ctrl));
    a[10]=20; a[4]=2;
    assert(persisted_dacl(b,sizeof b,0,&out,&len,&ctrl));
    sd[16]=44;
    assert(persisted_dacl(b,sizeof b,0,&out,&len,&ctrl));
    sd[16]=0;
    assert(!persisted_dacl(b,sizeof b,0,&out,&len,&ctrl) && !out && !len);
}
