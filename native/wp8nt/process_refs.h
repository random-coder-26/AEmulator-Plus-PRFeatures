/* Per-process references to child process objects. No host PID is ever
 * derived from a guest handle. Zero denotes a free entry. */
#define REF_BASE 0xa000u
#define REF_COUNT 128u
typedef struct { unsigned slot_plus_one, access, attrs; } ProcessRef;
static ProcessRef refs[REF_COUNT];

static ProcessRef *process_ref(unsigned h) {
    unsigned i=(h-REF_BASE)/4;
    return !(h&3) && i<REF_COUNT ? refs+i : NULL;
}
static unsigned new_ref(unsigned slot,unsigned access,unsigned attrs) {
    for (unsigned i=0;i<REF_COUNT;i++) if (!refs[i].slot_plus_one) {
        refs[i]=(ProcessRef){slot+1,access,attrs};
        return REF_BASE+4*i;
    }
    return 0;
}
static int referenced(unsigned slot) {
    for (unsigned i=0;i<REF_COUNT;i++) if (refs[i].slot_plus_one==slot+1) return 1;
    return 0;
}
