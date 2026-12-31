#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t B;
typedef uint32_t U;
static U u32(const B *p) { U n; memcpy(&n,p,4); return n; }
static U u16(const B *p) { return p[0]|p[1]<<8; }
struct ServiceToken {
    U sid_len; B sid[68]; U ngroups,nrestricted;
    struct { U size,attrs; B sid[68]; } groups[2],restricted[2];
};
#include "identify_access.h"
int main(void) {
    U map[]={1,2,4,7};
    U data[]={0x00300002,2,0x00140001,2,0x101,0x01000000,0,
                         0x00140000,0x10000000,0x101,0x05000000,18};
    B *acl=(B*)data;
    assert(ident_rights(acl,48,map,NULL,0)==5);
    struct ServiceToken tok={.ngroups=1};
    tok.groups[0].size=12;
    memcpy(tok.groups[0].sid,data+9,12);
    assert(!ident_rights(acl,48,map,&tok,0));
    tok.groups[0].attrs=4;
    assert(ident_rights(acl,48,map,&tok,0)==5);
    assert(!ident_rights(acl,48,map,&tok,1));
    assert(ident_map(0xe0000000,map)==7);
    for (U n=0;n<48;n++) assert(!ident_rights(acl,n,map,NULL,0));
    assert(!evaluate_rights(acl,48,map,NULL,0,1,0));
    data[11]=7;
    assert(evaluate_rights(acl,48,map,NULL,0,1,0)==5);
    data[11]=10;
    assert(!evaluate_rights(acl,48,map,NULL,0,1,0));
    assert(evaluate_rights(acl,48,map,NULL,0,1,1)==5);
    data[11]=1234;
    assert(!ident_rights(acl,48,map,NULL,0));
    data[11]=18; data[7]|=0x800;
    assert(!ident_rights(acl,48,map,NULL,0));
    data[7]=0x00140000; data[2]=0x00140002;
    assert(!ident_rights(acl,48,map,NULL,0));
    data[2]=0x00140001; data[9]=0xff01;
    assert(!ident_rights(acl,48,map,NULL,0));
}
