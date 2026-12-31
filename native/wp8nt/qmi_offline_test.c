#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef uint32_t U;
typedef unsigned char B;
static U u16(const B *p) { return p[0]|(p[1]<<8); }
#include "qmi_offline.h"

int main(void) {
    B request[16]={0,3,1,0x20,0,0,0},out[128];
    U reports=0;
    assert(!qmi_reply(2,request,6,out,&reports));
    assert(qmi_reply(2,request,7,out,&reports)==28);
    assert(out[0]==2 && u16(out+1)==259 && u16(out+3)==0x20 && u16(out+5)==21);
    assert(out[10]==0 && out[14]==1 && u16(out+15)==11 && out[26]==1 && !out[27]);
    request[3]=1; request[5]=4; request[7]=16; request[8]=2; request[10]=1;
    assert(!qmi_reply(2,request,11,out,&reports));
    request[8]=1;
    assert(qmi_reply(2,request,11,out,&reports)==14 && reports==1);
    request[3]=0x2d; request[5]=0;
    assert(qmi_reply(2,request,7,out,&reports)==18 && out[17]==3);
    request[3]=0xff;
    assert(qmi_reply(2,request,7,out,&reports)==14 && out[10]==1);
    return 0;
}
