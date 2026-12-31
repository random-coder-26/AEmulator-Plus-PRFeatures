#undef NDEBUG
#include <stdint.h>
#include <assert.h>
typedef uint32_t U;
static U page[1024];
#define SHARED 0
#define WORD(x) page[(x)/4]
#include "guest_clock.h"
int main(void) {
    uint64_t uptime=(1ull<<32)+7, wall=133000000000000000ull;
    refresh_clock(55,55+uptime*1000000,wall);
    assert(WORD(0x300)==10000000 && !WORD(0x304));
    assert(WORD(4)==1u<<24 && WORD(0x320)==7 && WORD(0x324)==1 && WORD(0x328)==1);
    assert(WORD(8)==70000 && WORD(12)==10000 && WORD(16)==10000);
    assert(WORD(20)==(U)wall && WORD(24)==wall>>32 && WORD(28)==WORD(24));
    assert(timer_deadline(-10,9,wall)==1009);
    assert(timer_deadline(wall-1,9,wall)==9);
    assert(timer_deadline(wall+5,9,wall)==509);
    assert(timer_deadline(INT64_MIN,9,wall)==UINT64_MAX);
    assert(timer_deadline(-1,UINT64_MAX-50,wall)==UINT64_MAX);
}
