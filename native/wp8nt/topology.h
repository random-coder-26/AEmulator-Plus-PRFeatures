/* ARMNT SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, one logical CPU in group 0.
 * Layout follows winnt.h GROUP_RELATIONSHIP and PROCESSOR_GROUP_INFO with
 * 32-bit KAFFINITY. The guest may probe the required length with a null buffer. */
static U topology_query(U kind,U out,U len,U ret) {
    static const U node[11]={1,44,0,0,0,0,0,0,1,0,0};
    static const U group[19]={[0]=4,[1]=76,[2]=0x00010001,[8]=0x101,[18]=1};
    if (kind!=1 && kind!=4) return 0xc000000d;
    U need=kind==4?sizeof group:sizeof node;
    if (ret && !writable(ret,4)) return 0xc0000005;
    if (ret) WORD(ret)=need;
    if (len<need) return 0xc0000004;
    if (!writable(out,need)) return 0xc0000005;
    memcpy(PTR(out),kind==4?group:node,need);
    return 0;
}
