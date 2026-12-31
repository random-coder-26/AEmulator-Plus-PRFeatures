/* A section owns the immutable PE layout. Views get private copies;
 * closing a file handle never invalidates an existing section. */
#include "wp8umd_bin.h"
#include <sys/stat.h>
#define WP8UMD_RECORD 0x7fff0001u
typedef struct { U record,preferred,bytes,open,named; Image layout; char name[512]; } ImageSection;
typedef struct { Image image; U *prot; ImageSection *section; } View;
static ImageSection images[256];
static View views[256];
static U nimages;

static View *view_at(U addr) {
    for (U j=0;j<256;j++) {
        Image m=views[j].image;
        if (addr-(U)(uintptr_t)m.base<m.size) return views+j;
    }
    return NULL;
}
static int view_access(U addr,U size,U mode) {
    View *v=view_at(addr);
    if (!v || !size) return 0;
    U off=addr-(U)(uintptr_t)v->image.base;
    if (size>v->image.size-off) return 0;
    for (U j=off/4096;j<=(off+size-1)/4096;j++)
        if (mode && v->prot[j]!=mode && !(v->prot[j]==0x40 && (mode==4 || mode==0x20)) && !(mode==4 && v->prot[j]==8)) return 0; // 8: write-copy data
    return 1;
}
static B *try_view(U addr,U len) {
    if (addr<65536 || (addr&65535) || addr>=0x7f000000 || len>0x7f000000-addr) return NULL;
    void *p=mmap(PTR(addr),len,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if (p==PTR(addr)) return p;
    if (p!=MAP_FAILED) munmap(p,len);
    return NULL;
}
static U source_record(U handle); /* MFT record behind a MainOS file handle, 0 if none */
static int data_image_fd(U file,const char **name);
static int image_call(const char *n,U *a) {
    U sp=a[13],ix=(a[0]-0x2000)/4;
    ImageSection *sec=(!(a[0]&3) && ix<nimages && images[ix].open)?images+ix:NULL;
    if (!strcmp(n,"NtCreateSection") && writable(sp,12) && (WORD(sp+4)&0x1000000)) {
        U file=WORD(sp+8)&~3u,f=(file-0xe00)/4;
        const char *path=NULL;
        int data_fd=data_image_fd(file,&path);
        U record=data_fd>=0?0x7fff0002u:f<nfiles && files[f]?files[f]:source_record(file);
        check(record && writable(a[0],4),"image file handle");
        U j=0;
        while (j<nimages && (images[j].record!=record || (path && strcasecmp(images[j].name,path)))) j++;
        check(j<256,"image section capacity");
        sec=images+j;
        if (j==nimages) {
            sec->record=record;
            B *b;
            if (data_fd>=0) {
                struct stat st;
                if (fstat(data_fd,&st) || st.st_size<512 || st.st_size>32*1024*1024) {
                    a[0]=0xc000007b; return 1;
                }
                sec->bytes=(U)st.st_size;
                b=malloc(sec->bytes);
                if (!b || pread(data_fd,b,sec->bytes,0)!=sec->bytes) {
                    free(b); a[0]=0xc000009c; return 1;
                }
            } else if (record==WP8UMD_RECORD) {
                sec->bytes=(U)sizeof wp8umd_dll;
                b=(B *)wp8umd_dll;
            } else {
                b=stream(mft+1024*record,&sec->bytes);
            }
            // Resource-only DLLs may carry a different COFF machine.
            // Reject unsupported executable images through NT, without killing the caller.
            U pe=sec->bytes>=512?u32(b+60):0;
            int valid=pe && pe<=sec->bytes-248 && u16(b)==0x5a4d && u32(b+pe)==0x4550 &&
                      u16(b+pe+20)==224 && u16(b+pe+24)==0x10b && u32(b+pe+116)>=2;
            if (valid && u16(b+pe+4)!=0x1c4) {
                U count=u16(b+pe+6);
                valid=count && count<=(sec->bytes-pe-248)/40 && !u32(b+pe+40) &&
                      !u32(b+pe+128) && u32(b+pe+116)>=3 && u32(b+pe+136);
                for (U k=0;valid && k<count;k++)
                    if (u32(b+pe+248+40*k+36)&0x20000020) valid=0;
                fprintf(stderr,"resource image machine=%x allowed=%d\n",u16(b+pe+4),valid);
            }
            if (!valid) {
                if (record!=WP8UMD_RECORD) free(b);
                *sec=(ImageSection){0};
                a[0]=0xc000007b;
                return 1;
            }
            sec->layout=layout_image(b,sec->bytes,0);
            sec->preferred=u32(b+u32(b+60)+52);
            if (path) snprintf(sec->name,sizeof sec->name,"%s",path);
            else if (f<nfiles && files[f]==record) strcpy(sec->name,file_names[f]);
            else snprintf(sec->name,sizeof sec->name,"record %u",record);
            if (record!=WP8UMD_RECORD) free(b);
            nimages++;
        }
        sec->open++;
        if (a[2] && readable(a[2],24) && WORD(a[2]+8)) sec->named=1;
        WORD(a[0])=0x2000+j*4;
        fprintf(stderr,"SEC_IMAGE %s base=%08x size=%x\n",sec->name,sec->preferred,sec->layout.size);
    } else if (!strcmp(n,"NtQuerySection") && sec && a[1]==2 && a[3]==4) {
        // The image section has not been pre-relocated by the kernel.
        check(writable(a[2],4) && readable(sp,4),"section relocation information");
        WORD(a[2])=0;
        if (WORD(sp)) { check(writable(WORD(sp),4),"section result length"); WORD(WORD(sp))=4; }
    } else if (!strcmp(n,"NtClose") && sec) {
        sec->open--;
    } else if (!strcmp(n,"NtClose") && !(a[0]&3) && (a[0]-0xe00)/4<nfiles) {
        files[(a[0]-0xe00)/4]=0;
    } else if (!strcmp(n,"NtQueryInformationFile") && !(a[0]&3) && (a[0]-0xe00)/4<nfiles && files[(a[0]-0xe00)/4] &&
               readable(sp,4) && (WORD(sp)==4 || WORD(sp)==55)) {
        if (!writable(a[1],8)) { a[0]=0xc0000005; return 1; }
        if (WORD(sp)==55) { WORD(a[1]+4)=0; WORD(a[1])=a[0]=0xc000000d; return 1; }
        if (a[3]<40) { WORD(a[1]+4)=0; WORD(a[1])=a[0]=0xc0000004; return 1; }
        if (!writable(a[2],40)) { a[0]=0xc0000005; return 1; }
        U rec=files[(a[0]-0xe00)/4];
        memset(PTR(a[2]),0,40);
        if (rec==WP8UMD_RECORD) {
            WORD(a[2]+32)=0x20;
        } else {
            B *attr=attribute(mft+1024*rec,0x10,0,NULL);
            if (attr && !attr[8] && u16(attr+20)+36<=u32(attr+4)) memcpy(PTR(a[2]),attr+u16(attr+20),36);
            if (u16(mft+1024*rec+22)&2) WORD(a[2]+32)|=16;
        }
        WORD(a[1])=0; WORD(a[1]+4)=40;
    } else if (!strcmp(n,"NtQuerySecurityObject") && !(a[0]&3) && (a[0]-0xe00)/4<nfiles && files[(a[0]-0xe00)/4] &&
               readable(sp,4)) {
        static const U sd[]={0x80040001,20,32,0,48,
                0x101,0x05000000,18,0x201,0x05000000,32,544,
                0x001c0002,1,0x00140000,0x1f01ff,0x101,0x05000000,18};
        U ret=WORD(sp);
        if (!writable(ret,4)) { a[0]=0xc0000005; return 1; }
        WORD(ret)=sizeof sd;
        if (a[3]<sizeof sd) { a[0]=0xc0000023; return 1; }
        if (!writable(a[2],sizeof sd)) { a[0]=0xc0000005; return 1; }
        memcpy(PTR(a[2]),sd,sizeof sd);
    } else if (!strcmp(n,"NtSetSecurityObject") && !(a[0]&3) && (a[0]-0xe00)/4<nfiles && files[(a[0]-0xe00)/4]) {
        a[0]=0; return 1;
    } else if (!strcmp(n,"NtQueryObject") && !(a[0]&3) && (a[0]-0xe00)/4<nfiles && files[(a[0]-0xe00)/4] &&
               a[1]==1 && readable(sp,4)) {
        char full[600];
        snprintf(full,sizeof full,"\\Device\\HarddiskVolume1\\Windows\\System32\\%s",file_names[(a[0]-0xe00)/4]);
        U bytes=2*(U)strlen(full),need=8+bytes+2,ret=WORD(sp);
        if (ret && !writable(ret,4)) { a[0]=0xc0000005; return 1; }
        if (ret) WORD(ret)=need;
        if (a[3]<need) { a[0]=0xc0000004; return 1; }
        if (!writable(a[2],need)) { a[0]=0xc0000005; return 1; }
        WORD(a[2])=bytes|((bytes+2)<<16); WORD(a[2]+4)=a[2]+8;
        for (U j=0;j<=bytes/2;j++) ((uint16_t*)PTR(a[2]+8))[j]=(B)full[j];
    } else if (!strcmp(n,"NtMapViewOfSection") && sec) {
        check(a[1]==~0u && writable(sp,24) && writable(a[2],4) && writable(WORD(sp+8),4),"map image");
        U preferred=sec->preferred,addr=WORD(a[2]),size=sec->layout.size;
        U out=WORD(sp+8),offset=WORD(sp+4);
        check(!offset || (readable(offset,8) && !u64(PTR(offset))),"nonzero view offset");
        U j=0;
        while (j<256 && views[j].section) j++;
        check(j<256,"image views");
        B *p=try_view(addr?addr:preferred,size);
        if (!addr && !p) {
            for (U base=0x40000000;base<0x60000000 && !p;base+=0x10000) p=try_view(base,size);
        }
        if (!p) { a[0]=0xc0000018; return 1; }
        View *v=views+j;
        v->section=sec; v->image=sec->layout; v->image.base=p;
        v->prot=calloc(size/4096,sizeof(U));
        check(v->prot!=NULL,"view protections");
        memcpy(p,sec->layout.base,size);
        protect_image(v->image,v->prot);
        WORD(a[2])=(U)(uintptr_t)p; WORD(out)=size;
        a[0]=p==PTR(preferred)?0:0x40000003; // STATUS_IMAGE_NOT_AT_BASE
        fprintf(stderr,"P%u mapped %s at %08x status=%x\n",WORD(TEB+32),sec->name,WORD(a[2]),a[0]);
        return 1;
    } else if (!strcmp(n,"NtUnmapViewOfSection") && a[0]==~0u && view_at(a[1])) {
        View *v=view_at(a[1]);
        U base=(U)(uintptr_t)v->image.base;
        a32jit_invalidate(jit,base,base+v->image.size);
        check(!munmap(v->image.base,v->image.size),"unmap image");
        free(v->prot);
        memset(v,0,sizeof *v);
    } else return 0;
    a[0]=0;
    return 1;
}
