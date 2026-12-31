#undef NDEBUG
#include <assert.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
typedef uint32_t U;
typedef uint8_t B;
static struct {
    U rpc_host; B boot_id[16];
    struct GuestUuid { B node[6]; U sequence,initialized; uint64_t next; } uuids;
} boot,*session=&boot;
static U ram[128],lock;
#define TEB 0
#define PTR(x) ((B*)ram+(x))
#define WORD(x) ram[(x)/4]
static int readable(U p,U n) {return p && p<sizeof ram && n<=sizeof ram-p;}
#define writable readable
static uint64_t system_time(void) { return 123; }
static void reg_lock(void) {assert(!lock); lock=1;}
static void reg_unlock(void) {assert(lock); lock=0;}
#include "uuid_service.h"
int main(void) {
    U args[]={64,72,76,80};
    assert(uuid_call("NtAllocateUuids",args) && args[0]==0x40020056 && WORD(64)==123);
    boot.rpc_host=76; WORD(TEB+32)=68; args[0]=96;
    assert(uuid_call("NtSetUuidSeed",args) && args[0]==0xc0000061);
    WORD(TEB+32)=76; args[0]=96; memcpy(PTR(96),"012345",6);
    assert(uuid_call("NtSetUuidSeed",args) && !args[0]);
    args[0]=64;
    assert(uuid_call("NtAllocateUuids",args) && !args[0] && !memcmp(PTR(80),PTR(96),6));
    assert(WORD(64)==124 && WORD(72)==1 && WORD(76)==1 && !lock);
}
