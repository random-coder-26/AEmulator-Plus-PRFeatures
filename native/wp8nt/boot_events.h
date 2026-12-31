/* Core readiness describes the headless NT session, not the success of
 * every auto-start service. No guest event is set by this observer. */
enum { BOOT_UMS=1, BOOT_SAM=2, BOOT_AUTO=4, BOOT_REG=8, BOOT_LSA_END=16,
       BOOT_SCM_END=32, BOOT_ACT=64, BOOT_EPM=128, BOOT_ALL=255 };
static void boot_observe(U stage) {
    U old=__atomic_fetch_or(&session->boot_events,stage,__ATOMIC_ACQ_REL);
    if (old==BOOT_ALL || (old|stage)!=BOOT_ALL) return;
    U failures=__atomic_load_n(&session->failed_children,__ATOMIC_ACQUIRE);
    fprintf(stderr,"WP8 core ready failed_children=%u\n",failures);
    if (getenv("WP8_HEADLESS")) dprintf(93,"WP8_CORE_READY %u\n",failures);
}
static void boot_signal(U pid,const char *name) {
    if (pid==44 && !strcmp(name,"UMSSERVICESSTARTED")) boot_observe(BOOT_UMS);
    if (pid==60 && !strcmp(name,"\\SAM_SERVICE_STARTED")) boot_observe(BOOT_SAM);
    if (pid==52 && !strcmp(name,"SC_AUTOSTARTCOMPLETE")) boot_observe(BOOT_AUTO);
}
