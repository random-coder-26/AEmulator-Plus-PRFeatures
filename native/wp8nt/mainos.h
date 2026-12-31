/* Read-only MainOS reader for the RM820 retail layout. No disk mounting,
 * path extraction, writes, journal replay or host filesystem forwarding.
 * Only contiguous, initialized, uncompressed, unnamed DATA streams. */
#include <ctype.h>
static FILE *raw;
static B data_gpt[128];
static U data_partition;
static uint64_t volume,volume_size;
static U cluster;
static B *mft;
static U records,system32;
static uint64_t u64(const B *p) { return u32(p) | ((uint64_t)u32(p+4)<<32); }
static void read_at(uint64_t off,B *buf,U size) {
    check(!fseeko(raw,off,SEEK_SET) && fread(buf,1,size,raw)==size,"short disk read");
}
static int equal_name(B *wide,U len,const char *name) {
    if (strlen(name)!=len) return 0;
    for (U j=0;j<len;j++)
        if (wide[2*j+1] || tolower(wide[2*j])!=tolower((unsigned char)name[j])) return 0;
    return 1;
}
static int fix_record(B *r) {
    if (memcmp(r,"FILE",4) || !(u16(r+22)&1)) return 0;
    U off=u16(r+4);
    check(off<=504 && u16(r+6)==3,"unsupported MFT fixups");
    for (U j=1;j<=2;j++) {
        B *end=r+512*j-2;
        check(u16(end)==u16(r+off),"torn MFT record");
        memcpy(end,r+off+2*j,2);
    }
    return 1;
}
static B *attribute(B *r,U kind,U parent,const char *name) {
    for (U off=u16(r+20);off<=1016;) {
        B *a=r+off;
        U type=u32(a),size=u32(a+4);
        if (type==0xffffffff) break;
        check(size>=24 && size<=1024-off,"MFT attribute");
        if (kind==type && !a[9]) {
            if (!name) return a;
            U val=u16(a+20);
            check(!a[8] && val+66<=size,"FILE_NAME");
            B *v=a+val;
            U len=v[64];
            if (val+66+2*len<=size && u32(v)==parent && equal_name(v+66,len,name)) return a;
        }
        off+=size;
    }
    return NULL;
}
static U find_record(U parent,const char *name) {
    for (U j=0;j<records;j++) {
        B *r=mft+1024*j;
        if (r[0] && attribute(r,0x30,parent,name)) return j;
    }
    check(0,name);
    return 0;
}
static U number(B *p,U n) {
    U val=0;
    for (U j=0;j<n;j++) val|=(U)p[j]<<(8*j);
    return val;
}
static B *stream(B *record,U *length) {
    B *a=attribute(record,0x80,0,NULL);
    check(a && u32(a+4)>=64 && a[8] && !u16(a+12) && !u64(a+16),"unsupported NTFS stream");
    U off=u16(a+32);
    check(off>=64 && off<u32(a+4),"runlist");
    B *run=a+off;
    U n=*run&15,m=*run>>4;
    check(n && n<=4 && m && m<=4 && off+1+n+m<u32(a+4) && !run[1+n+m],"fragmented stream");
    uint64_t disk_off=(uint64_t)number(run+1+n,m)*cluster;
    uint64_t size=u64(a+48);
    check(size && size<=16*1024*1024 && size<=u64(a+56) &&
          size<=(uint64_t)number(run+1,n)*cluster && disk_off+size<=volume_size,"stream bounds");
    B *out=malloc(size);
    check(out!=NULL,"NTFS buffer");
    read_at(volume+disk_off,out,size);
    *length=size;
    return out;
}
static void open_disk(const char *path) {
    raw=fopen(path,"rb");
    check(raw!=NULL,path);
    B b[1024];
    read_at(512,b,512);
    check(!memcmp(b,"EFI PART",8) && u32(b+84)==128 && u32(b+80)<=4096 && u64(b+72)<4096,"GPT");
    uint64_t table=u64(b+72)*512;
    U count=u32(b+80);
    for (U j=0;j<count;j++) {
        read_at(table+128*j,b,128);
        if (equal_name(b+56,4,"Data") && !u16(b+64)) {
            memcpy(data_gpt,b,128); data_partition=j+1;
        }
        if (equal_name(b+56,6,"MainOS") && !u16(b+68)) {
            uint64_t first=u64(b+32),last=u64(b+40);
            check(first && first<=last && last<(1u<<28),"partition bounds");
            volume=first*512; volume_size=(last-first+1)*512;
        }
    }
    check(volume!=0,"missing MainOS");
    read_at(volume,b,512);
    check(!memcmp(b+3,"NTFS    ",8) && u16(b+11)==512 && b[13] && b[64]==246,"NTFS layout");
    cluster=512*b[13];
    check(u64(b+48)<volume_size/cluster,"MFT start");
    read_at(volume+u64(b+48)*cluster,b,1024);
    check(fix_record(b),"MFT header");
    U len;
    mft=stream(b,&len);
    records=len/1024;
    for (U j=0;j<records;j++) {
        B *r=mft+1024*j;
        if (!fix_record(r)) r[0]=0;
    }
    system32=find_record(find_record(5,"Windows"),"System32");
    fprintf(stderr,"MainOS: %u records, System32 #%u\n",records,system32);
}
static U find_mft_path(const char *rel) {
    char copy[256];
    if (strlen(rel)>=sizeof copy) return records;
    strcpy(copy,rel);
    U node=5;
    char *save=NULL;
    for (char *part=strtok_r(copy,"\\",&save);part;part=strtok_r(NULL,"\\",&save)) {
        U j=0;
        for (;j<records;j++) if (mft[j*1024] && attribute(mft+j*1024,0x30,node,part)) break;
        if (j==records) return records;
        node=j;
    }
    return node;
}
static B *read_system(const char *name,U *len) {
    if (strchr(name,'\\')) {
        U node=find_mft_path(name);
        check(node<records,name);
        return stream(mft+1024*node,len);
    }
    return stream(mft+1024*find_record(system32,name),len);
}
