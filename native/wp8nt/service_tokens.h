/* Guest-only logon objects. Never use a guest ID as a host credential.
 * An owner of ~0u denotes a slot being populated before publication. */
#define LOGON_BASE 0xd000u
static U publish_token(U owner,struct ServiceToken t) {
    for (U i=0;i<256;i++) {
        struct ServiceToken *p=&session->tokens[i];
        U empty=0;
        if (!__atomic_compare_exchange_n(&p->owner,&empty,~0u,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) continue;
        p->access=t.access; p->type=t.type; p->sid_len=t.sid_len;
        memcpy(p->auth,t.auth,sizeof t.auth); memcpy(p->sid,t.sid,t.sid_len);
        p->nrestricted=t.nrestricted; p->filter=t.filter;
        memcpy(p->restricted,t.restricted,t.nrestricted*sizeof t.restricted[0]);
        p->package_len=t.package_len; memcpy(p->package,t.package,t.package_len);
        p->ngroups=t.ngroups; p->npriv=t.npriv;
        memcpy(p->groups,t.groups,t.ngroups*sizeof t.groups[0]);
        memcpy(p->priv,t.priv,t.npriv*sizeof t.priv[0]);
        __atomic_store_n(&p->owner,owner,__ATOMIC_RELEASE);
        return LOGON_BASE+4*i;
    }
    return 0;
}
static struct ServiceToken *logon_token(U h) {
    U i=(h-LOGON_BASE)/4;
    if ((h&3) || i>=256 || __atomic_load_n(&session->tokens[i].owner,__ATOMIC_ACQUIRE)!=generic_pid) return NULL;
    return session->tokens+i;
}
static int service_token_call(const char *n,U *a) {
    U sp=a[13];
    if (generic_pid==60 && !strcmp(n,"NtCreateTokenEx") && (a[3]==1 || a[3]==2)) {
        if (!writable(a[0],4) || !readable(sp,12) || !readable(WORD(sp),8) || !readable(WORD(sp+8),8)) return 0;
        U sid=WORD(WORD(sp+8));
        if (!readable(sid,8) || PTR(sid)[0]!=1 || PTR(sid)[1]>15) return 0;
        struct ServiceToken t={.type=a[3],.access=a[1],.sid_len=8+4*PTR(sid)[1]};
        if (!readable(sid,t.sid_len)) return 0;
        memcpy(t.sid,PTR(sid),t.sid_len); memcpy(t.auth,PTR(WORD(sp)),8);
        if (!readable(sp,20)) return 0;
        U groups=WORD(sp+12),priv=WORD(sp+16);
        if (!readable(groups,4) || !readable(priv,4)) return 0;
        t.ngroups=WORD(groups); t.npriv=WORD(priv);
        if (t.ngroups>TOKEN_GROUPS || t.npriv>64 || !readable(groups,4+8*t.ngroups) || !readable(priv,4+12*t.npriv)) {
            fprintf(stderr,"LSA NtCreateTokenEx rejected ngroups=%u npriv=%u\n",t.ngroups,t.npriv);
            return 0;
        }
        for (U i=0;i<t.ngroups;i++) {
            U s=WORD(groups+4+8*i);
            if (!readable(s,8) || PTR(s)[0]!=1 || PTR(s)[1]>15) return 0;
            U len=8+4*PTR(s)[1];
            if (!readable(s,len)) return 0;
            t.groups[i].size=len; t.groups[i].attrs=WORD(groups+8+8*i);
            memcpy(t.groups[i].sid,PTR(s),len);
        }
        memcpy(t.priv,PTR(priv+4),12*t.npriv);
        U h=publish_token(generic_pid,t);
        if (h) WORD(a[0])=h;
        fprintf(stderr,"LSA guest token %x type %u\n",h,t.type);
        a[0]=h?0:0xc000009a; return 1;
    }
    struct ServiceToken *t;
    if (!strcmp(n,"NtDuplicateObject") && (a[0]==~0u || a[0]==0x7f00+generic_pid) &&
        (a[2]==~0u || ((generic_pid==60 || known_service_pid(generic_pid)) &&
         (a[2]==0x7f34 || known_service_pid(a[2]-0x7f00) || a[2]==0x7f00+MOBILEUI_PID))) &&
        (t=logon_token(a[1]))) {
        if (!readable(sp,12) || !writable(a[3],4)) return 0;
        U opts=WORD(sp+8),pid=a[2]==~0u?generic_pid:(a[2]-0x7f00);
        struct ServiceToken copy=*t;
        if (!(opts&2)) copy.access=WORD(sp);
        U h=publish_token(pid,copy);
        if (h) {
            WORD(a[3])=h;
            if (opts&1) __atomic_store_n(&t->owner,0,__ATOMIC_RELEASE);
        }
        fprintf(stderr,"guest token transfer P%u -> P%u handle %x\n",generic_pid,pid,h);
        a[0]=h?0:0xc000009a; return 1;
    }
    if (!strcmp(n,"NtQuerySecurityAttributesToken") && (a[0]==~3u || a[0]==~4u || a[0]==~5u)) {
        if (!readable(sp,8) || !writable(WORD(sp+4),4)) { a[0]=0xc0000005; return 1; }
        if (a[2]>256 || (a[2] && !readable(a[1],8*a[2]))) { a[0]=0xc000000d; return 1; }
        WORD(WORD(sp+4))=12;
        if (WORD(sp)<12) { a[0]=0xc0000023; return 1; }
        if (!writable(a[3],12)) { a[0]=0xc0000005; return 1; }
        WORD(a[3])=1; WORD(a[3]+4)=0; WORD(a[3]+8)=0;
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtCreateLowBoxToken") && session->launch_ui && generic_pid>=68 && (t=logon_token(a[1]))) {
        if (!writable(a[0],4)) { a[0]=0xc0000005; return 1; }
        struct ServiceToken copy=*t;
        // ARMNT stack arguments are PackageSid, CapabilityCount,
        // Capabilities, HandleCount and Handles. Keep the guest-provided
        // capability SIDs on the actual token used during process creation.
        if (!readable(sp,12)) { a[0]=0xc0000005; return 1; }
        U package=WORD(sp),count=WORD(sp+4),list=WORD(sp+8);
        if (!readable(package,8) || *PTR(package)!=1 || PTR(package)[1]>15 ||
            count>TOKEN_GROUPS-copy.ngroups || (count && !readable(list,count*8))) {
            a[0]=0xc000000d; return 1;
        }
        copy.package_len=8+4*PTR(package)[1];
        if (!readable(package,copy.package_len)) { a[0]=0xc0000005; return 1; }
        memcpy(copy.package,PTR(package),copy.package_len);
        for (U j=0;j<count;j++) {
            U sid=WORD(list+8*j);
            if (!readable(sid,8) || *PTR(sid)!=1 || PTR(sid)[1]>15) { a[0]=0xc0000078; return 1; }
            U size=8+4*PTR(sid)[1];
            if (!readable(sid,size)) { a[0]=0xc0000005; return 1; }
            typeof(copy.groups[0]) *g=&copy.groups[copy.ngroups++];
            g->size=size; g->attrs=WORD(list+8*j+4);
            memcpy(g->sid,PTR(sid),size);
        }
        fprintf(stderr,"P%u lowbox capabilities=%u groups=%u\n",generic_pid,count,copy.ngroups);
        if (a[2]) copy.access=a[2];
        U h=publish_token(generic_pid,copy);
        if (h) WORD(a[0])=h;
        a[0]=h?0:0xc000009a; return 1;
    }
    if (!(t=logon_token(a[0]))) return 0;
    if (!strcmp(n,"NtDuplicateToken") && readable(sp,8)) {
        U type=WORD(sp),out=WORD(sp+4);
        if (!writable(out,4)) { a[0]=0xc0000005; return 1; }
        if (type!=1 && type!=2) { a[0]=0xc000000d; return 1; }
        struct ServiceToken copy=*t;
        copy.type=type;
        if (a[1]) copy.access=a[1];
        U h=publish_token(generic_pid,copy);
        if (h) WORD(out)=h;
        a[0]=h?0:0xc000009a; return 1;
    }
    if (!strcmp(n,"NtFilterToken") && session->launch_ui && generic_pid>=68 && readable(sp,8)) {
        U out=WORD(sp+4);
        if (!writable(out,4)) { a[0]=0xc0000005; return 1; }
        struct ServiceToken copy=*t;
        U h=publish_token(generic_pid,copy);
        if (h) WORD(out)=h;
        a[0]=h?0:0xc000009a; return 1;
    }
    if (!strcmp(n,"NtPrivilegeCheck")) {
        if (!(t->access&8)) { a[0]=0xc0000022; return 1; }
        U set=a[1];
        if (!readable(set,8) || !writable(a[2],1)) { a[0]=0xc0000005; return 1; }
        U count=WORD(set),all=WORD(set+4);
        if (count>64 || all>1) { a[0]=0xc000000d; return 1; }
        if (!writable(set,8+12*count)) { a[0]=0xc0000005; return 1; }
        U hits=0;
        for (U j=0;j<count;j++) {
            U entry=set+8+j*12;
            WORD(entry+8)&=0x7fffffff;
            for (U k=0;k<t->npriv;k++) if (t->priv[k][0]==WORD(entry) &&
                    t->priv[k][1]==WORD(entry+4) && (t->priv[k][2]&2)) {
                WORD(entry+8)|=0x80000000u;
                hits++;
                break;
            }
        }
        *PTR(a[2])=all?hits==count:hits!=0;
        fprintf(stderr,"P%u guest privilege matches %u/%u\n",generic_pid,hits,count);
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtClose")) { __atomic_store_n(&t->owner,0,__ATOMIC_RELEASE); a[0]=0; return 1; }
    if (!strcmp(n,"NtQuerySecurityObject") && a[1]==4 && readable(sp,4)) {
        /* Self-relative DACL with one LocalSystem access-allowed ACE. */
        static const U sd[]={0x80040001,0,0,0,20,0x001c0002,1,0x00140000,0xf01ff,0x101,0x05000000,18};
        U ret=WORD(sp);
        if (!writable(ret,4)) { a[0]=0xc0000005; return 1; }
        WORD(ret)=sizeof sd;
        if (a[3]<sizeof sd) { a[0]=0xc0000023; return 1; }
        if (!writable(a[2],sizeof sd)) { a[0]=0xc0000005; return 1; }
        memcpy(PTR(a[2]),sd,sizeof sd);
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtQuerySecurityAttributesToken")) {
        /* The emulator has no package claims on ordinary service tokens. */
        if (!readable(sp,8) || !writable(WORD(sp+4),4)) { a[0]=0xc0000005; return 1; }
        if (a[2]>256 || (a[2] && !readable(a[1],8*a[2]))) { a[0]=0xc000000d; return 1; }
        if (!(t->access&8)) { a[0]=0xc0000022; return 1; }
        WORD(WORD(sp+4))=12;
        if (WORD(sp)<12) { a[0]=0xc0000023; return 1; }
        if (!writable(a[3],12)) { a[0]=0xc0000005; return 1; }
        WORD(a[3])=1; WORD(a[3]+4)=0; WORD(a[3]+8)=0;
        a[0]=0; return 1;
    }
    /* SCM requests WRITE_RESTRICTED with no disabled groups or deleted privileges. */
    if (!strcmp(n,"NtFilterToken") && a[1]==8 && !a[2] && !a[3] && !t->filter && readable(sp,8)) {
        U src=WORD(sp),out=WORD(sp+4);
        if (!writable(out,4) || !readable(src,4)) { a[0]=0xc0000005; return 1; }
        U count=WORD(src);
        if (!count || count>32 || !readable(src,4+8*count)) { a[0]=0xc000000d; return 1; }
        struct ServiceToken copy=*t;
        copy.filter=8; copy.nrestricted=count;
        for (U i=0;i<count;i++) {
            U sid=WORD(src+4+8*i);
            if (!readable(sid,8) || PTR(sid)[0]!=1 || PTR(sid)[1]>15) { a[0]=0xc0000078; return 1; }
            U len=8+4*PTR(sid)[1];
            if (!readable(sid,len)) { a[0]=0xc0000005; return 1; }
            copy.restricted[i].size=len;
            copy.restricted[i].attrs=7;
            memcpy(copy.restricted[i].sid,PTR(sid),len);
        }
        U h=publish_token(generic_pid,copy);
        if (h) WORD(out)=h;
        fprintf(stderr,"P%u restricted service token %x SIDs=%u\n",generic_pid,h,count);
        a[0]=h?0:0xc000009a; return 1;
    }
    if (!strcmp(n,"NtAdjustGroupsToken") && !a[1] && !a[3] && readable(sp,8) && !WORD(sp)) {
        U p=a[2],status=0;
        if (!readable(p,4) || WORD(p)>TOKEN_GROUPS || !readable(p,4+8*WORD(p))) return 0;
        for (U i=0;i<WORD(p);i++) {
            U sid=WORD(p+4+8*i),enabled=WORD(p+8+8*i)&4;
            if (!readable(sid,8) || PTR(sid)[1]>15) return 0;
            U len=8+4*PTR(sid)[1];
            if (!readable(sid,len)) return 0;
            U j=0;
            while (j<t->ngroups && (t->groups[j].size!=len || memcmp(t->groups[j].sid,PTR(sid),len))) j++;
            if (j==t->ngroups) { status=0x106; continue; }
            if ((!enabled && (t->groups[j].attrs&1)) || (enabled && (t->groups[j].attrs&16))) {
                status=0xc000005d; break;
            }
            t->groups[j].attrs=(t->groups[j].attrs&~4u)|enabled;
            if (known_service_pid(generic_pid)) {
                struct ServiceToken *primary=session->primary+(generic_pid-SVCHOST_PID)/8;
                if (j<primary->ngroups && primary->groups[j].size==len && !memcmp(primary->groups[j].sid,PTR(sid),len))
                    __atomic_store_n(&primary->groups[j].attrs,t->groups[j].attrs,__ATOMIC_RELEASE);
            }
        }
        fprintf(stderr,"P%u group adjustment %x\n",generic_pid,status);
        a[0]=status; return 1;
    }
    if (!strcmp(n,"NtQueryInformationToken") && readable(sp,4)) {
        U ret=WORD(sp),c=a[1],len=c==1?8+t->sid_len:c==10?56:c==8||c==12||c==18||c==20||c==21||c==26||c==29||c==31?4:0;
        if (c==31) len=4+t->package_len;
        U count=c==11?t->nrestricted:t->ngroups;
        typeof(t->groups[0]) *list=c==11?t->restricted:t->groups;
        if (c==2 || c==11) {
            len=4+8*count;
            for (U i=0;i<count;i++) len+=list[i].size;
        } else if (c==3) len=4+12*t->npriv;
        else if (c==4 || c==5) len=4+t->sid_len;
        else if (c==6) len=20+t->sid_len;
        if (len) {
            if (!writable(ret,4)) return 0;
            WORD(ret)=len;
            if (a[3]<len) { a[0]=0xc0000023; return 1; }
            if (!writable(a[2],len)) return 0;
            if (c==1) {
                WORD(a[2])=a[2]+8; WORD(a[2]+4)=0; memcpy(PTR(a[2]+8),t->sid,t->sid_len);
            } else if (c==31) {
                WORD(a[2])=t->package_len?a[2]+4:0;
                memcpy(PTR(a[2]+4),t->package,t->package_len);
            } else if (c==2 || c==11) {
                WORD(a[2])=count;
                U out=a[2]+4+8*count;
                for (U i=0;i<count;i++) {
                    WORD(a[2]+4+8*i)=out; WORD(a[2]+8+8*i)=list[i].attrs;
                    memcpy(PTR(out),list[i].sid,list[i].size);
                    out+=list[i].size;
                }
            } else if (c==3) {
                WORD(a[2])=t->npriv; memcpy(PTR(a[2]+4),t->priv,12*t->npriv);
            } else if (c==4 || c==5) {
                // Guest service logons use a private primary group matching the user.
                WORD(a[2])=a[2]+4;
                memcpy(PTR(a[2]+4),t->sid,t->sid_len);
            } else if (c==6) {
                // A self-only default ACL, with an access-allowed ACE for this SID.
                U out=a[2];
                WORD(out)=out+4;
                WORD(out+4)=2 | ((len-4)<<16);
                WORD(out+8)=1;
                WORD(out+12)=(8+t->sid_len)<<16;
                WORD(out+16)=0x10000000u;
                memcpy(PTR(out+20),t->sid,t->sid_len);
            } else if (c==10) {
                U stats[14]={a[0],0,t->auth[0],t->auth[1],~0u,0x7fffffff,t->type,2,0,0,0,0,generic_pid?generic_pid:1,1};
                memcpy(PTR(a[2]),stats,len);
            } else if (c==20) {
                // Unsplit service logons. Only an enabled Administrators membership counts.
                const U admin[]={0x201,0x05000000,32,544};
                WORD(a[2])=0;
                for (U i=0;i<t->ngroups;i++)
                    if (t->groups[i].size==sizeof admin && (t->groups[i].attrs&20)==4 &&
                        !memcmp(t->groups[i].sid,admin,sizeof admin)) WORD(a[2])=1;
            } else WORD(a[2])=c==8?t->type:c==18?1:c==21?!!t->filter:c==29?!!t->package_len:0;
            a[0]=0; return 1;
        }
    }
    if (strstr(n,"Token")) { token_access=t->access; a[0]=0x40; }
    return 0;
}
