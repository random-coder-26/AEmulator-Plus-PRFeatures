/* Limited DACL evaluator for guest LocalSystem and SCM service principals.
 * Unknown deny memberships and unsupported ACE types fail closed. */
static U ident_map(U bits,const U mapping[4]) {
    U result=bits&0x0fffffffu;
    for (U i=0;i<4;i++) if (bits&(0x80000000u>>i)) result|=mapping[i]&0x0fffffffu;
    return result;
}
static U evaluate_rights(const B *acl,U bytes,const U mapping[4],const struct ServiceToken *t,int restricted,int anonymous,int self_is_anonymous) {
    if (bytes<8 || u16(acl+2)!=bytes || (acl[0]!=2 && acl[0]!=4)) return 0;
    U grant=0,denied=0,pos=8;
    for (U j=0;j<u16(acl+4);j++) {
        if (pos>bytes || bytes-pos<16) return 0;
        const B *ace=acl+pos,*sid=ace+8;
        U n=u16(ace+2);
        if (n>bytes-pos || n!=16+4*sid[1] || sid[0]!=1 || sid[1]>15 || ace[0]>1) return 0;
        pos+=n;
        if (ace[1]&8) continue;
        U auth=u32(sid+4);
        int member=!u16(sid+2) && ((auth==0x05000000 &&
            ((sid[1]==1 && (u32(sid+8)==18 || u32(sid+8)==11)) ||
             (sid[1]==2 && u32(sid+8)==32 && u32(sid+12)==544))) ||
            (auth==0x01000000 && sid[1]==1 && !u32(sid+8)));
        if (anonymous) {
            // The default anonymous token excludes Everyone, Users and
            // Authenticated Users. Principal Self is supplied by the caller.
            member=!u16(sid+2) && auth==0x05000000 && sid[1]==1 &&
                (u32(sid+8)==7 || (u32(sid+8)==10 && self_is_anonymous));
        } else if (t) {
            U length=n-8;
            member=!restricted && t->sid_len==length && !memcmp(t->sid,sid,length);
            if (!restricted && self_is_anonymous && !u16(sid+2) && auth==0x05000000 && sid[1]==1 && u32(sid+8)==10) member=1;
            U count=restricted?t->nrestricted:t->ngroups;
            for (U i=0;i<count;i++) {
                const typeof(t->groups[0]) *g=restricted?t->restricted+i:t->groups+i;
                if (g->size==length && (restricted || (__atomic_load_n(&g->attrs,__ATOMIC_ACQUIRE)&20)==4)
                    && !memcmp(g->sid,sid,length)) member=1;
            }
        }
        U mask=ident_map(u32(ace+4),mapping);
        if (ace[0]==1) denied|=mask;
        else if (member) grant|=mask&~denied;
    }
    return grant;
}
static U ident_rights(const B *acl,U bytes,const U mapping[4],const struct ServiceToken *t,int restricted) {
    return evaluate_rights(acl,bytes,mapping,t,restricted,0,0);
}
