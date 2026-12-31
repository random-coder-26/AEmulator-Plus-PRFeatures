#undef NDEBUG
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
typedef uint32_t U;
typedef uint8_t B;
static U memory[512];
#define WORD(x) memory[(x)/4]
#define PTR(x) ((B *)memory+(x))
static int readable(U p,U n) { return p && p<sizeof memory && n<=sizeof memory-p; }
#define writable readable
static int guest_name(U us,char *path) { strcpy(path,"\\??\\C:\\Data\\OMADMDynCredsProv.done"); return 1; }
#include "volatile_files.h"
static U open_file(U disp,U access) {
    U a[16]={8,access,32,64,[13]=128};
    WORD(140)=disp; WORD(144)=0x20060; WORD(152)=0;
    assert(volatile_file_call("NtCreateFile",a));
    return a[0];
}
static U transfer(const char *n,U bytes) {
    U a[16]={WORD(8),[13]=128};
    WORD(128)=64; WORD(132)=256; WORD(136)=bytes; WORD(140)=0;
    assert(volatile_file_call(n,a));
    return a[0];
}
int main(void) {
    assert(open_file(1,0x80000000)==0xc0000034);
    assert(!open_file(2,0x40000000) && WORD(68)==2);
    assert(open_file(2,0x40000000)==0xc0000035);
    assert(transfer("NtReadFile",1)==0xc0000022);
    assert(transfer("NtWriteFile",65537)==0xc000007f);
    WORD(256)=1234;
    assert(!transfer("NtWriteFile",4) && WORD(68)==4);
    U q[16]={WORD(8),64,280,24,[13]=128};
    WORD(128)=5;
    assert(volatile_file_call("NtQueryInformationFile",q) && !q[0]);
    assert(WORD(280)==4096 && WORD(288)==4 && WORD(296)==1 && WORD(68)==24);
    q[0]=WORD(8); q[3]=8; WORD(128)=14; WORD(280)=2;
    assert(volatile_file_call("NtSetInformationFile",q) && !q[0]);
    q[0]=WORD(8);
    assert(volatile_file_call("NtQueryInformationFile",q) && !q[0] && WORD(280)==2);
    assert(!transfer("NtClose",0));
    assert(!open_file(1,0x80000000));
    WORD(256)=0;
    assert(!transfer("NtReadFile",8) && WORD(68)==4 && WORD(256)==1234);
    assert(transfer("NtReadFile",8)==0xc0000011);
    assert(!transfer("NtClose",0));
    assert(!open_file(3,0x80000000) && WORD(68)==1);
    WORD(256)=0;
    assert(!transfer("NtReadFile",4) && WORD(256)==1234);
}
