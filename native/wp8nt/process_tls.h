/* ARMNT ProcessTlsInformation. The scheduler cannot switch guest threads
 * within a syscall. Validate all targets before changing any TLS state. */
static U process_tls(U buf,U len) {
    if (len<16) return 0xc0000004;
    if ((buf&3) || !writable(buf,len)) return 0xc0000005;
    U op=WORD(buf+4),count=WORD(buf+8),index=WORD(buf+12);
    if (op>1 || count>(len-16)/12 || index>0xffff) return 0xc000000d;
    struct { U dest,old,fresh,tid; } plan[MAX_THREADS];
    U used=0,bytes=index*4;
    for (U i=0;i<nth && used<count;i++) {
        if (threads[i].state==FINISHED) continue;
        U teb=threads[i].teb;
        if (!teb || !writable(teb+0x2c,4)) continue;
        U vec=WORD(teb+0x2c);
        if (!vec && (!op || bytes)) continue;
        U fresh=WORD(buf+20+12*used),dest=teb+0x2c;
        if (op) {
            if ((fresh&3) || !writable(fresh,bytes+4) ||
                (bytes && !readable(vec,bytes))) return 0xc0000005;
        } else {
            if (vec>0xffffffffu-bytes || !writable(vec+bytes,4)) return 0xc0000005;
            dest=vec+bytes;
        }
        plan[used++]=(typeof(plan[0])){dest,WORD(dest),fresh,WORD(teb+0x24)};
    }
    for (U i=0;i<used;i++) {
        U e=buf+16+12*i,old=plan[i].old;
        if (op && bytes) memmove(PTR(plan[i].fresh),PTR(old),bytes);
        WORD(plan[i].dest)=plan[i].fresh;
        WORD(e+4)=(op && old==plan[i].dest)?0:old;
        WORD(e+8)=plan[i].tid;
        WORD(e)=2;
    }
    for (U i=used;i<count;i++) WORD(buf+16+12*i)=0;
    fprintf(stderr,"P%u ProcessTlsInformation op=%u index=%u applied=%u/%u\n",generic_pid,op,index,used,count);
    return 0;
}
