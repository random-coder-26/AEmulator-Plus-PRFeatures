#include <stddef.h>
#undef NDEBUG
#include <assert.h>
#include "process_refs.h"
int main(void) {
    assert(!process_ref(0x800) && !process_ref(~0u) && !process_ref(REF_BASE+1));
    unsigned h=new_ref(0,42,2), other=new_ref(0,43,0);
    assert(h!=other && referenced(0) && !referenced(1));
    assert(process_ref(h)->access==42 && process_ref(h)->attrs==2);
    *process_ref(h)=(ProcessRef){0};
    assert(referenced(0) && new_ref(15,0,0)==h && referenced(15));
    *process_ref(other)=(ProcessRef){0};
    assert(!referenced(0));
    for (unsigned i=1;i<REF_COUNT;i++) assert(new_ref(2,0,0));
    assert(!new_ref(3,0,0) && !process_ref(REF_BASE+4*REF_COUNT));
}
