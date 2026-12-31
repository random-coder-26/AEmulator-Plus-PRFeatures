// The cooperative guest has one active CPU per process. Refresh the
// three-word KSYSTEM_TIME fields together before returning to guest code.
static void shared_stamp(U offset,uint64_t value) {
    WORD(SHARED+offset+8)=(U)(value>>32);
    WORD(SHARED+offset)=(U)value;
    WORD(SHARED+offset+4)=(U)(value>>32);
}
#define GUEST_QPC_HZ 10000000u
static void refresh_clock(uint64_t start,uint64_t now,uint64_t wall) {
    uint64_t elapsed=now>=start?(now-start)/100:0;
    // ARMNT QueryPerformanceFrequency reads QpcFrequency directly.
    WORD(SHARED+0x300)=GUEST_QPC_HZ;
    WORD(SHARED+0x304)=0;
    shared_stamp(8,elapsed);
    shared_stamp(0x14,wall);
    WORD(SHARED+4)=1u<<24; // one tick per millisecond
    shared_stamp(0x320,elapsed/10000);
}
// Convert a relative or absolute NT due time to a monotonic deadline.
// Saturate very long waits rather than wrapping into an immediate wake.
static uint64_t timer_deadline(int64_t due,uint64_t now,uint64_t wall) {
    uint64_t ticks=due<0 ? 0-(uint64_t)due : (uint64_t)due>wall ? (uint64_t)due-wall : 0;
    return ticks>(UINT64_MAX-now)/100 ? UINT64_MAX : now+ticks*100;
}
