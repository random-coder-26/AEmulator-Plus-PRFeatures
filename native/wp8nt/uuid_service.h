/* Guest RPC UUID state, shared only within a running boot. No host MAC. */
static int uuid_call(const char *n,U *a) {
    struct GuestUuid *u=&session->uuids;
    if (!strcmp(n,"NtSetUuidSeed")) {
        if (!session->rpc_host || WORD(TEB+32)!=session->rpc_host) { a[0]=0xc0000061; return 1; }
        if (!readable(a[0],6)) { a[0]=0xc0000005; return 1; }
        reg_lock();
        memcpy(u->node,PTR(a[0]),6);
        u->sequence=(u->sequence+1)&0x3fff;
        u->initialized=1;
        reg_unlock();
        fprintf(stderr,"P%u RPC UUID node initialized\n",WORD(TEB+32));
        a[0]=0; return 1;
    }
    if (strcmp(n,"NtAllocateUuids")) return 0;
    if (!writable(a[0],8) || !writable(a[1],4) || !writable(a[2],4) || !writable(a[3],6)) {
        a[0]=0xc0000005; return 1;
    }
    reg_lock();
    if (!u->initialized) {
        memcpy(u->node,session->boot_id,6);
        u->node[0]|=1; // local UUID node, not a network adapter address
        u->initialized=1;
    }
    uint64_t now=system_time();
    if (now<u->next) now=u->next;
    u->next=now+1;
    memcpy(PTR(a[0]),&now,8);
    WORD(a[1])=1; WORD(a[2])=u->sequence;
    memcpy(PTR(a[3]),u->node,6);
    U result=(u->node[0]&1)?0x40020056u:0;
    reg_unlock();
    a[0]=result; return 1;
}
