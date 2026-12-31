/* Graphics layers 1 and 2: display discovery and a blit-only present path
 * through D3DKMT.
 * win32k syscall numbers are read from the firmware's gdi32.dll export stubs
 * (movw r12, svc #1, bx lr). Structure layouts are the 32-bit WDDM ones,
 * checked against the Wine and ReactOS d3dkmthk.h headers (WDDM 1.2 form).
 * The allocation private data {GFX_MAGIC, width, height, format} is our own
 * contract, not a Qualcomm or Microsoft driver format. */
#include "wp8umd_proto.h"
#define GFX_WIDTH 768 /* Lumia 920 (RM-820) WXGA panel */
#define GFX_HEIGHT 1280
#define GFX_FIRST_ID 0x1000u
#define GFX_IDS 0x1000u
#define GFX_HANDLE 0x40000000u
#define GFX_ADAPTERS 16u
#define GFX_ALLOCS 256u
#define GFX_DEVICE (GFX_HANDLE+0x100u)
#define GFX_ALLOC (GFX_HANDLE+0x200u)
#define GFX_MAGIC 0x41475057u /* "WPGA" */
#define GFX_ALLOC_BASE 0x6c000000u
#define GFX_ALLOC_LIMIT 0x74000000u
#define GFX_ALLOC_STRIDE 0x00400000u
#define GFX_PIXELS (GFX_WIDTH*GFX_HEIGHT)
/* Shared with a viewer: 16-byte header, then top-down BGRA rows. */
typedef struct { U magic,width,height,frames,pixels[GFX_PIXELS]; } GfxFrame;
static GfxFrame *gfx_frame;
static int gfx_device_open;
static U gfx_vblank_count, gfx_present_count, gfx_present_refresh;
static uint64_t gfx_vblank_qpc, gfx_present_qpc;
static uint64_t gfx_qpc_now(void) {
    return mono_ns()/100;
}
static U umd_log_n_va, umd_log_va;
#define GFX_SYNC (GFX_HANDLE+0x300u)
#define GFX_CONTEXT (GFX_HANDLE+0x400u)
#define GFX_QUEUE_BASE 0x74000000u
static struct { U type,count,limit,shared,owner; } gfx_sync[64];
/* Session handles identify the exporting device's fence. Rendering is
 * synchronous in this UMD. No queued GPU work outlives a submission. */
static void gfx_release_sync(U k) {
    U id=gfx_sync[k].shared;
    if (id && gfx_sync[k].owner)
        __atomic_compare_exchange_n(&session->shared_fences[id&63],&id,0,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    gfx_sync[k]=(typeof(gfx_sync[0])){0};
}
static U gfx_export_fence(U k) {
    U seq=__atomic_add_fetch(&session->fence_serial,1,__ATOMIC_RELAXED);
    for (U j=0;j<64;j++) {
        U id=0x50000000u|((seq&0x3fffffu)<<6)|j,empty=0;
        if (__atomic_compare_exchange_n(&session->shared_fences[j],&empty,id,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED)) {
            gfx_sync[k].shared=id; gfx_sync[k].owner=1;
            return id;
        }
    }
    return 0;
}
static B gfx_queue[8];
static U gfx_priority[8];
static void gfx_drop_queue(U k) {
    munmap(PTR(GFX_QUEUE_BASE+k*0x100000),0x100000);
    gfx_queue[k]=0;
}
static struct { U base,size,width,height,locked,export_id,import_id; int used; } gfx_alloc[GFX_ALLOCS];
static char *gfx_names[GFX_IDS];
static B gfx_open[GFX_ADAPTERS];
/* Walk a gdi32 or user32 image. Records id -> name, or returns the Thumb address of want. */
static U gfx_exports(Image i,const char *want) {
    B *d=at(i,i.exp,40);
    U count=u32(d+24),nf=u32(d+20);
    check(count<=65536 && nf<=65536,"gdi32 export count");
    B *names=at(i,u32(d+32),4*count),*ord=at(i,u32(d+36),2*count),*func=at(i,u32(d+28),4*nf);
    for (U j=0;j<count;j++) {
        char *name=str(i,u32(names+4*j));
        if (want && strcmp(want,name)) continue;
        U idx=u16(ord+2*j);
        check(idx<nf,"gdi32 export ordinal");
        U r=u32(func+4*idx);
        if (want) return (U)(uintptr_t)at(i,r,1);
        if (!(r&1) || (r>=i.exp && r-i.exp<i.expSize) || r-1>i.size || i.size-(r-1)<8) continue;
        B *code=at(i,r-1,8);
        U h1=u16(code),h2=u16(code+2);
        if ((h2&0x0f00)!=0x0c00 || (h2&0x8000) || u32(code+4)!=0x4770df01) continue;
        U imm=((h1>>10)&1)<<11 | ((h2>>12)&7)<<8 | (h2&255),id;
        if ((h1&0xfbf0)==0xf240) id=(h1&15)<<12 | imm;           /* movw */
        else if ((h1&0xfbff)==0xf04f && imm>=0x400) {            /* mov.w, rotated */
            U turn=imm>>7,byte=128|(imm&127);
            id=byte>>turn | byte<<(32-turn);
        } else continue;
        if (id-GFX_FIRST_ID<GFX_IDS && !gfx_names[id-GFX_FIRST_ID])
            check((gfx_names[id-GFX_FIRST_ID]=strdup(name))!=NULL,"gdi32 name");
    }
    check(!want,want);
    return 0;
}
/* NULL for win32k services that neither DLL does not export by name. */
static const char *gfx_name(U id) {
    static int loaded;
    if (!loaded) {
        U n;
        B *file=read_system("gdi32.dll",&n);
        Image i=layout_image(file,n,0);
        free(file);
        gfx_exports(i,NULL);
        free(i.base);
        file=read_system("user32.dll",&n);
        i=layout_image(file,n,0);
        free(file);
        gfx_exports(i,NULL);
        /* RM820 USER32 EnumDisplaySettingsExW calls a private Thumb stub.
         * Confirm the wrapper's BL target and the exact service stub. */
        if (i.size>=0x1a20 && u32(i.base+0x1444)==0xfae8f000 &&
            u32(i.base+0x1a18)==0x0c04f241 && u32(i.base+0x1a1c)==0x4770df01)
            gfx_names[4]="NtUserEnumDisplaySettings";
        if (i.size>=0x1a08 && u32(i.base+0x1652)==0xf9d5f000 &&
            u32(i.base+0x1a00)==0x0c01f241 && u32(i.base+0x1a04)==0x4770df01)
            gfx_names[1]="NtUserDisplayConfigGetDeviceInfo";
        if (i.size>=0x1a18 && u32(i.base+0x12c8)==0xfba2f000 &&
            u32(i.base+0x1a10)==0x0c03f241 && u32(i.base+0x1a14)==0x4770df01)
            gfx_names[3]="NtUserEnumDisplayDevices";
        free(i.base);
        loaded=1;
    }
    return id-GFX_FIRST_ID<GFX_IDS?gfx_names[id-GFX_FIRST_ID]:NULL;
}
static int gfx_adapter(U h) { U k=h-GFX_HANDLE-1; return k<GFX_ADAPTERS && gfx_open[k]; }
static GfxFrame *gfx_framebuffer(void) {
    if (gfx_frame) return gfx_frame;
    const char *path=getenv("WP8_FB");
    if (generic_image && !strcasecmp(generic_image,"Programs\\OOBE\\oobe.exe") && getenv("WP8_CLIENT_FB"))
        path=getenv("WP8_CLIENT_FB");
    int fd=path?open(path,O_RDWR|O_CREAT|O_CLOEXEC,0600):-1;
    if (path && (fd<0 || ftruncate(fd,sizeof(GfxFrame)))) { if (fd>=0) close(fd); return NULL; }
    void *m=mmap(NULL,sizeof(GfxFrame),PROT_READ|PROT_WRITE,path?MAP_SHARED:MAP_PRIVATE|MAP_ANONYMOUS,fd,0);
    if (fd>=0) close(fd);
    if (m==MAP_FAILED) return NULL;
    gfx_frame=m;
    gfx_frame->magic=0x42465057u; /* "WPFB" */
    gfx_frame->width=GFX_WIDTH; gfx_frame->height=GFX_HEIGHT;
    return gfx_frame;
}
static int gfx_index(U h) { U k=h-GFX_ALLOC-1; return k<GFX_ALLOCS && gfx_alloc[k].used?(int)k:-1; }
/* Shared flip chains may rotate to an allocation which the software
 * driver has never populated. Keep a client-local snapshot at the guest
 * fence. Only use it for an unwritten peer in the same display chain. */
static U pending_import;
static void gfx_submit_client(void) {
    if (!pending_import) return;
    U slot=pending_import-1;
    pending_import=0;
    struct SharedTexture *t=&session->textures[slot];
    if (!generic_pid || !__atomic_load_n(&t->live,__ATOMIC_ACQUIRE)) return;

    U first=0;
    for (U j=0;j<4;j++) {
        if (__atomic_load_n(&session->client_frames[j].pid,__ATOMIC_ACQUIRE)==generic_pid) { first=j; break; }
    }
    for (U j=first;j<4;j++) {
        struct ClientFrame *f=&session->client_frames[j];
        U zero=0;
        if (!__atomic_compare_exchange_n(&f->pid,&zero,generic_pid,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE) && zero!=generic_pid) continue;
        __atomic_add_fetch(&f->seq,1,__ATOMIC_ACQ_REL);
        memcpy(f->pixels,session->texture_data[slot],sizeof f->pixels);
        U seq=__atomic_add_fetch(&f->seq,1,__ATOMIC_RELEASE);
        if (seq<=4) fprintf(stderr,"P%u submitted shared slot %u at fence\n",generic_pid,slot);
        break;
    }
}
static const U *gfx_client_source(U id,const U *original) {
    struct SharedTexture *t=&session->textures[id-1];
    // An older allocation may already be populated. Sample the latest
    // completed client fence across the entire rotating display chain.
    U pid=__atomic_load_n(&t->client,__ATOMIC_ACQUIRE);
    if (!pid) return original;
    for (U j=0;j<4;j++) {
        struct ClientFrame *f=&session->client_frames[j];
        if (__atomic_load_n(&f->pid,__ATOMIC_ACQUIRE)!=pid) continue;
        U seq=__atomic_load_n(&f->seq,__ATOMIC_ACQUIRE);
        /* Keep the last complete surface while the producer writes. Never
         * fall back to a rotating, possibly several-frames-old allocation
         * just because a fence raced the compositor's copy. */
        static U snapshot[2][GFX_PIXELS];
        static U cached_pid,cached_seq,front;
        const U *previous=cached_pid==pid?snapshot[front]:original;
        if (!seq) return original;
        if ((seq&1) || (cached_pid==pid && cached_seq==seq)) return previous;
        memcpy(snapshot[front^1],f->pixels,sizeof snapshot[0]);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (seq==__atomic_load_n(&f->seq,__ATOMIC_RELAXED) && pid==__atomic_load_n(&f->pid,__ATOMIC_ACQUIRE)) {
            front^=1; cached_pid=pid; cached_seq=seq;
            static U restores;
            if (++restores<=4) fprintf(stderr,"P%u sampled submitted P%u frame for slot %u\n",generic_pid,pid,id-1);
            return snapshot[front];
        }
        if (pid==__atomic_load_n(&f->pid,__ATOMIC_ACQUIRE)) return previous;
    }
    return original;
}
static void gfx_free(U k) {
    if (gfx_alloc[k].import_id) {
        U pid=generic_pid;
        __atomic_compare_exchange_n(&session->textures[gfx_alloc[k].import_id-1].client,&pid,0,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
        if (pending_import==gfx_alloc[k].import_id) pending_import=0;
    }
    munmap(PTR(gfx_alloc[k].base),gfx_alloc[k].size);
    if (gfx_alloc[k].export_id)
        __atomic_store_n(&session->textures[gfx_alloc[k].export_id-1].live,0,__ATOMIC_RELEASE);
    gfx_alloc[k]=(typeof(gfx_alloc[0])){0};
}
/* D3DKMT_CREATEALLOCATION with one D3DDDI_ALLOCATIONINFO2 (56 bytes). */
static B *gfx_map_texture(U sz,U slot) {
    B *want=NULL;
    for (U addr=GFX_ALLOC_BASE;addr<=GFX_ALLOC_LIMIT-sz;addr+=0x10000u) {
        int clash=0;
        for (U j=0;j<GFX_ALLOCS;j++) if (gfx_alloc[j].used && addr<gfx_alloc[j].base+gfx_alloc[j].size && addr+sz>gfx_alloc[j].base) { clash=1; addr=(gfx_alloc[j].base+gfx_alloc[j].size-0x10000u); break; }
        if (clash) continue;
        void *m=slot<16?mmap(PTR(addr),sz,PROT_READ|PROT_WRITE,MAP_SHARED,session_fd,
                              session->texture_data[slot]-(B*)session):
                         mmap(PTR(addr),sz,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if (m==PTR(addr)) { want=m; break; }
        if (m!=MAP_FAILED) munmap(m,sz);
    }
    return want;
}
#define GFX_GLOBAL 0x51000000u
static U gfx_resource(U p,int open) {
    if (!writable(p,open?44:28)) return 0xc0000005;
    U slot=WORD(p+4)-GFX_GLOBAL;
    fprintf(stderr,"P%u %s shared device=%x global=%x\n",generic_pid,open?"open":"query",WORD(p),WORD(p+4));
    if (!gfx_device_open || WORD(p)!=GFX_DEVICE) return 0xc000000d;
    if (slot>=16 || !__atomic_load_n(&session->textures[slot].live,__ATOMIC_ACQUIRE)) return 0xc0000008;
    struct SharedTexture *t=&session->textures[slot];
    if (!open) {
        if (WORD(p+8) && t->rt_size) {
            if (WORD(p+12)<t->rt_size) return 0xc0000023;
            if (!writable(WORD(p+8),t->rt_size)) return 0xc0000005;
            memcpy(PTR(WORD(p+8)),t->rt,t->rt_size);
        }
        WORD(p+12)=t->rt_size; WORD(p+16)=32; WORD(p+20)=t->priv_size; WORD(p+24)=1;
        return 0;
    }
    U info=WORD(p+12),rt=WORD(p+16),priv=WORD(p+24),data=WORD(p+32);
    fprintf(stderr,"shared open count=%x info=%x rt=%x/%u priv=%x/%u data=%x/%u\n",WORD(p+8),info,rt,WORD(p+20),priv,WORD(p+28),data,WORD(p+36));
    if (WORD(p+8)!=1 || WORD(p+20)<t->rt_size || WORD(p+28)<t->priv_size || WORD(p+36)<32) return 0xc000000d;
    if (!writable(info,12) || !writable(data,32) || (t->rt_size && !writable(rt,t->rt_size)) ||
        (t->priv_size && !writable(priv,t->priv_size))) return 0xc0000005;
    U k=0;
    while (k<GFX_ALLOCS && gfx_alloc[k].used) k++;
    if (k==GFX_ALLOCS) return 0xc000009a;
    B *base=gfx_map_texture(t->bytes,slot);
    if (!base) return 0xc0000017;
    gfx_alloc[k]=(typeof(gfx_alloc[0])){.base=(U)(uintptr_t)base,.size=t->bytes,
        .width=u32(t->allocation+4),.height=u32(t->allocation+8),.used=1,.import_id=slot+1};
    __atomic_store_n(&t->client,generic_pid,__ATOMIC_RELEASE);
    if (t->rt_size) memcpy(PTR(rt),t->rt,t->rt_size);
    if (t->priv_size) memcpy(PTR(priv),t->priv,t->priv_size);
    memcpy(PTR(data),t->allocation,32);
    WORD(info)=WORD(p+40)=GFX_ALLOC+1+k; WORD(info+4)=data; WORD(info+8)=32;
    return 0;
}
static U gfx_create_allocation(U p) {
    if (!writable(p,44)) return 0xc0000005;
    fprintf(stderr,"P%u allocation flags=%x rt=%u driver=%u resource=%x\n",generic_pid,WORD(p+36),WORD(p+16),WORD(p+24),WORD(p+4));
    U info=WORD(p+32);
    if (!gfx_device_open || WORD(p)!=GFX_DEVICE || WORD(p+28)!=1) return 0xc000000d;
    if (!writable(info,56)) return 0xc0000005;
    U data=WORD(info+8);
    U len=WORD(info+12),w=0,h=0;
    if (WORD(info+4) || (len!=16 && len!=32 && len!=280)) return 0xc000000d;
    if (!readable(data,len)) return 0xc0000005;
    if (len==280) {
        if (WORD(data)!=len || !WORD(data+24) || WORD(data+24)>GFX_ALLOC_STRIDE) return 0xc000000d;
    } else if (len==32) {
        U req=WORD(data); w=WORD(data+4); h=WORD(data+8);
        if (!req || req>GFX_ALLOC_STRIDE) return 0xc000000d;
    } else {
        w=WORD(data+4); h=WORD(data+8);
        U format=WORD(data+12);
        if (WORD(data)!=GFX_MAGIC || !w || w>GFX_WIDTH || !h || h>GFX_HEIGHT || (format!=21 && format!=22))
            return 0xc000000d;
    }
    U k=0;
    while (k<GFX_ALLOCS && gfx_alloc[k].used) k++;
    if (k==GFX_ALLOCS) return 0xc000009a;
    U sz;
    if (len==280) {
        U req=WORD(data+24);
        for (U o=4;o<64;o+=4) { U v=WORD(data+o); if (v>req && v<=GFX_ALLOC_STRIDE) req=v; }
        sz=(req<0x100000u)?0x100000u:((req+0xffffu)&~0xffffu);
        if (sz>GFX_ALLOC_STRIDE) sz=GFX_ALLOC_STRIDE;
    } else if (len==32) {
        sz=(WORD(data)+0xffffu)&~0xffffu;
        if (sz>GFX_ALLOC_STRIDE) sz=GFX_ALLOC_STRIDE;
    } else sz=(w*h*4+0xffffu)&~0xffffu;
    if (!sz) sz=0x10000u;
    U slot=16;
    if (len==32 && (WORD(p+36)&2)) {
        U rt=WORD(p+16),priv=WORD(p+24);
        if (rt>4096 || priv>1024 || (rt && !readable(WORD(p+12),rt)) ||
            (priv && !readable(WORD(p+20),priv))) return 0xc000000d;
        slot=__atomic_fetch_add(&session->next_texture,1,__ATOMIC_RELAXED);
        if (slot>=16) return 0xc000009a;
        struct SharedTexture *t=&session->textures[slot];
        t->bytes=sz; t->rt_size=rt; t->priv_size=priv;
        if (rt) memcpy(t->rt,PTR(WORD(p+12)),rt);
        if (priv) memcpy(t->priv,PTR(WORD(p+20)),priv);
        memcpy(t->allocation,PTR(data),32);
    }
    B *want=gfx_map_texture(sz,slot);
    if (!want) return 0xc0000017;
    gfx_alloc[k].base=(U)(uintptr_t)want; gfx_alloc[k].size=sz;
    gfx_alloc[k].used=1; gfx_alloc[k].width=w; gfx_alloc[k].height=h; gfx_alloc[k].locked=0;
    WORD(info)=GFX_ALLOC+1+k;
    if (slot<16) {
        gfx_alloc[k].export_id=slot+1;
        WORD(p+4)=WORD(info); WORD(p+8)=GFX_GLOBAL+slot;
        __atomic_store_n(&session->textures[slot].live,1,__ATOMIC_RELEASE);
    }
    if (len==280 || len==32) {
        WORD(info+24)=(U)(uintptr_t)want; WORD(info+28)=0;
        if (len==280)
            fprintf(stderr,"gfx alloc280 #%u base=%x sz=%x w24=%x w28=%x w32=%x w36=%x\n",k,(U)(uintptr_t)want,sz,WORD(data+24),WORD(data+28),WORD(data+32),WORD(data+36));
    }
    return 0;
}
/* Copy a rectangle of an allocation to the screen. Supports Blt (gfx-test) and Flip (DXGI/D3D11). */
/* Zero is reserved for an incomplete WPFB frame. Publish the next
 * sequence only when the entire primary surface has been copied. */
static U begin_frame(GfxFrame *f) {
    U old=__atomic_exchange_n(&f->frames,0,__ATOMIC_ACQ_REL);
    return old==~0u?1:old+1;
}
/* Per-allocation activity since it was last presented. A flip that redraws only
 * part of the screen relies on the rest of that buffer still being current. */
static struct { U draws,clears,copies; int x0,y0,x1,y1; } gfx_damage[GFX_ALLOCS];
static void gfx_damaged(int k,int x0,int y0,int x1,int y1) {
    if (x1<=x0 || y1<=y0) return;
    if (gfx_damage[k].x1<=gfx_damage[k].x0) {
        gfx_damage[k].x0=x0; gfx_damage[k].y0=y0; gfx_damage[k].x1=x1; gfx_damage[k].y1=y1;
        return;
    }
    if (x0<gfx_damage[k].x0) gfx_damage[k].x0=x0;
    if (y0<gfx_damage[k].y0) gfx_damage[k].y0=y0;
    if (x1>gfx_damage[k].x1) gfx_damage[k].x1=x1;
    if (y1>gfx_damage[k].y1) gfx_damage[k].y1=y1;
}
static U gfx_present(U p) {
    if (!readable(p,76)) return 0xc0000005;
    U owner=WORD(p),flags=WORD(p+72);
    int is_ctx=(owner-GFX_CONTEXT)<8 && gfx_queue[owner-GFX_CONTEXT];
    int k=gfx_index(WORD(p+12));
    if (!gfx_device_open || (owner!=GFX_DEVICE && !is_ctx)) return 0xc000000d;
    if ((flags&2) || is_ctx) {
        GfxFrame *f=gfx_framebuffer();
        if (!f) return 0xc0000001;
        U fr=begin_frame(f);
        U bytes_presented=0;
        if (k>=0) {
            U bytes=GFX_PIXELS*4u;
            if (bytes>gfx_alloc[k].size) bytes=gfx_alloc[k].size;
            memcpy(f->pixels,PTR(gfx_alloc[k].base),bytes);
            bytes_presented=bytes;
        }
        __atomic_store_n(&f->frames,fr,__ATOMIC_RELEASE);
        gfx_present_count=fr;
        gfx_present_refresh=gfx_vblank_count+1;
        gfx_present_qpc=gfx_qpc_now();
        fprintf(stderr,"gfx present frame=%u flags=%x owner=%x src=%x k=%d",fr,flags,owner,WORD(p+12),k);
        if (k>=0) {
            U hash=2166136261u;
            const U *px=(const U *)PTR(gfx_alloc[k].base);
            for (U i=0;i<bytes_presented/4;i+=97) hash=(hash^px[i])*16777619u;
            fprintf(stderr," draws=%u clears=%u copies=%u box=%d,%d,%d,%d hash=%08x",
                    gfx_damage[k].draws,gfx_damage[k].clears,gfx_damage[k].copies,
                    gfx_damage[k].x0,gfx_damage[k].y0,gfx_damage[k].x1,gfx_damage[k].y1,hash);
            memset(&gfx_damage[k],0,sizeof gfx_damage[k]);
        }
        fputc('\n',stderr);
        return 0;
    }
    if (k<0) return 0xc000000d;
    /* Blt, optionally with DstRectValid and SrcRectValid. */
    if (!(flags&1) || (flags&~0xc1u) || WORD(p+8) || WORD(p+16) || WORD(p+56)) return 0xc00000bb;
    U w=gfx_alloc[k].width,h=gfx_alloc[k].height;
    U dst[4]={0,0,w,h},src[4]={0,0,w,h};
    if (flags&0x40) memcpy(dst,PTR(p+24),16);
    if (flags&0x80) memcpy(src,PTR(p+40),16);
    /* Unsigned comparisons also reject negative coordinates. */
    if (src[2]>w || src[3]>h || src[0]>=src[2] || src[1]>=src[3] ||
        dst[2]>GFX_WIDTH || dst[3]>GFX_HEIGHT || dst[0]>=dst[2] || dst[1]>=dst[3] ||
        dst[2]-dst[0]!=src[2]-src[0] || dst[3]-dst[1]!=src[3]-src[1]) return 0xc000000d;
    GfxFrame *f=gfx_framebuffer();
    if (!f) return 0xc0000001;
    U fr=begin_frame(f);
    const U *from=(const U *)PTR(gfx_alloc[k].base);
    for (U y=0;y<src[3]-src[1];y++)
        memcpy(f->pixels+(dst[1]+y)*GFX_WIDTH+dst[0],from+(src[1]+y)*w+src[0],4*(src[2]-src[0]));
    __atomic_store_n(&f->frames,fr,__ATOMIC_RELEASE);
    return 0;
}
/* Returns 0 if the service is not implemented here. */
static int gfx_call(const char *n,U *a) {
    U p=a[0];
    if (!strcmp(n,"NtUserEnumDisplayDevices")) {
        U out=a[2];
        if (a[1]) a[0]=0x8000001a;
        else if (!writable(out,840)) a[0]=0xc0000005;
        else if (WORD(out)!=840) a[0]=0xc000000d;
        else {
            const char *device=p?"\\\\.\\DISPLAY1\\Monitor0":"\\\\.\\DISPLAY1";
            const char *title=p?"RM820 panel":"Aemu virtual display";
            memset(PTR(out+4),0,836);
            for (U j=0;device[j];j++) PTR(out+4)[2*j]=device[j];
            for (U j=0;title[j];j++) PTR(out+68)[2*j]=title[j];
            WORD(out+324)=p?3:5;
            a[0]=0;
        }
        return 1;
    }
    if (!strcmp(n,"NtUserDisplayConfigGetDeviceInfo")) {
        if (!readable(p,20)) { a[0]=0xc0000005; return 1; }
        U kind=WORD(p),len=WORD(p+4);
        fprintf(stderr,"display config type=%x bytes=%u luid=%x.%x id=%x\n",kind,len,WORD(p+12),WORD(p+8),WORD(p+16));
        // RM820 DXGI private adapter/source record. The two device ID
        // sets describe the same synthetic adapter. No physical GPU.
        if (kind==~1u && len==0x76c && WORD(p+8)==1 && !WORD(p+12) && !WORD(p+16)) {
            if (!writable(p,len)) { a[0]=0xc0000005; return 1; }
            memset(PTR(p+20),0,len-20);
            WORD(p+0x18)=WORD(p+0x33c)=0xfffe;
            WORD(p+0x1c)=WORD(p+0x340)=1;
            WORD(p+0x664)=GFX_WIDTH; WORD(p+0x668)=GFX_HEIGHT;
            const char *adapter="Aemu virtual display",*device="\\\\.\\DISPLAY1";
            for (U j=0;adapter[j];j++) PTR(p+0x354)[2*j]=adapter[j];
            for (U j=0;device[j];j++) PTR(p+0x66c)[2*j]=device[j];
            a[0]=0;
            return 1;
        }
        U need=kind==1?84:kind==4?276:0;
        if (!need) a[0]=0xc00000bb;
        else if (len<need || WORD(p+8)!=1 || WORD(p+12) || (kind==1 && WORD(p+16))) a[0]=0xc000000d;
        else if (!writable(p,need)) a[0]=0xc0000005;
        else {
            const char *name=kind==1?"\\\\.\\DISPLAY1":"\\\\?\\ROOT#DISPLAY#0000#{5b45201d-f2f2-4f3b-85bb-30ff1f953599}";
            memset(PTR(p+20),0,need-20);
            for (U j=0;name[j];j++) PTR(p+20)[2*j]=name[j];
            a[0]=0;
        }
        return 1;
    }
    if (!strcmp(n,"D3DKMTQueryAdapterInfo")) {
        if (!readable(p,16)) a[0]=0xc0000005;
        else if (!gfx_adapter(WORD(p))) a[0]=0xc000000d;
        else {
            U kind=WORD(p+4),out=WORD(p+8),len=WORD(p+12);
            fprintf(stderr,"adapter query type=%u bytes=%u\n",kind,len);
            U need=kind==0?1424:kind==1?524:kind==17?12:kind==3?24:kind==4?16:(kind==5 || kind==6)?12:kind==9?48:kind==18?8:
                   (kind==11 || kind==13 || kind==15 || kind==16 || kind==19 || kind==20)?4:0;
            if (!need) a[0]=0xc00000bb;
            else if (len!=need) a[0]=0xc000000d;
            else if (!writable(out,need)) a[0]=0xc0000005;
            else if (kind==9 && WORD(out)) a[0]=0xc000000d;
            else {
                U requested=WORD(out);
                memset(PTR(out),0,need);
                if (kind==1) {
                    fprintf(stderr,"display driver interface %u\n",requested);
                    WORD(out)=requested;
                    const char *e=getenv("WP8_UMD");
                    int use_umd=session && session->launch_ui && (!e || strcmp(e,"0"));
                    if (use_umd ? (requested==0 || requested>2) : (requested>1)) { a[0]=0xc0000034; return 1; }
                    const char *driver=use_umd?"C:\\Windows\\System32\\wp8umd.dll":"C:\\Windows\\System32\\qcdx9um8960.dll";
                    for (U j=0;driver[j];j++) PTR(out+4)[2*j]=driver[j];
                }
                if (!kind) { WORD(out)=1424; WORD(out+4)=2; WORD(out+12)=1; WORD(out+0x70)=256u<<10; }
                if (kind==3) WORD(out+16)=128u<<20; // integrated, 128 MiB shared budget
                if (kind==4) {
                    U id[]={0x57503841,0x42734132,0x18ea4ea8,0x00000001};
                    memcpy(PTR(out),id,sizeof id);
                }
                if (kind==9) {
                    U mode[]={GFX_WIDTH,GFX_HEIGHT,21,60,60,1,1,1,1,1,0};
                    memcpy(PTR(out+4),mode,sizeof mode);
                }
                if (kind==13) WORD(out)=1200; // WDDM 1.2
                if (kind==15) WORD(out)=3; // render and display
                a[0]=0;
            }
        }
        return 1;
    }
    if (!strcmp(n,"NtUserEnumDisplaySettings")) {
        U mode=a[1],out=a[2];
        fprintf(stderr,"display mode query index=%x name=%x flags=%x\n",mode,p,a[3]);
        if (mode && mode!=~0u && mode!=~1u) a[0]=0x8000001a;
        else if (!writable(out,220)) a[0]=0xc0000005;
        else if (u16(PTR(out+68))<220) a[0]=0xc000000d;
        else {
            memset(PTR(out),0,220);
            const char *device="\\\\.\\DISPLAY1";
            for (U j=0;device[j];j++) PTR(out)[2*j]=device[j];
            WORD(out+64)=0x00010401; WORD(out+68)=220;
            WORD(out+72)=0x007c00a0; // bpp, width, height, flags, Hz, position, orientation
            WORD(out+168)=32; WORD(out+172)=GFX_WIDTH; WORD(out+176)=GFX_HEIGHT;
            WORD(out+184)=60;
            a[0]=0;
        }
        return 1;
    }
    // Guest-only scheduling metadata. Never change Android priorities.
    static U priority=2;
    if (!strcmp(n,"D3DKMTSetProcessSchedulingPriorityClass") ||
        !strcmp(n,"D3DKMTGetProcessSchedulingPriorityClass")) {
        if (p!=~0u) a[0]=0xc0000008;
        else if (!strcmp(n,"D3DKMTSetProcessSchedulingPriorityClass")) {
            if (a[1]>5) a[0]=0xc000000d;
            else { priority=a[1]; a[0]=0; }
        } else if (!writable(a[1],4)) a[0]=0xc0000005;
        else { WORD(a[1])=priority; a[0]=0; }
        return 1;
    }
    if (!strcmp(n,"RegisterSharedInputGlobal")) {
        // Guest VA owned by this session process. Never dereference it
        // from another process, or retain it across process teardown.
        static U input_global;
        a[0]=generic_pid==MOBILEUI_PID && !(p&3) && writable(p,4) &&
             __atomic_load_n(&session->ui_owner,__ATOMIC_ACQUIRE)==generic_pid &&
             (!input_global || input_global==p);
        if (a[0]) input_global=p;
        return 1;
    }
    if (!strcmp(n,"RegisterSessionWorkerThread")) {
        // There is no window/input queue yet. Keep registered workers
        // asleep in the guest scheduler while other threads continue.
        a[0]=!p && current && generic_pid==MOBILEUI_PID &&
             __atomic_load_n(&session->ui_owner,__ATOMIC_ACQUIRE)==generic_pid;
        if (a[0]) threads[current].state=WAIT_UI;
        return 1;
    }
    if (!strcmp(n,"RegisterSessionProcess")) {
        // RM820 MobileUI calls this with two zero arguments and tests BOOL.
        U expected=0;
        a[0]=session->launch_ui && generic_pid==MOBILEUI_PID && !p && !a[1] &&
             __atomic_compare_exchange_n(&session->ui_owner,&expected,generic_pid,0,
                                         __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
        return 1;
    }
    if (!strcmp(n,"RegisterSessionPort")) {
        static U session_port;
        a[0]=generic_pid==MOBILEUI_PID && p &&
             __atomic_load_n(&session->ui_owner,__ATOMIC_ACQUIRE)==generic_pid &&
             (!session_port || session_port==p);
        if (a[0]) session_port=p;
        return 1;
    }
    if (!strcmp(n,"D3DKMTOpenAdapterFromLuid")) {
        if (!writable(p,12)) a[0]=0xc0000005;
        else if (WORD(p)!=1 || WORD(p+4)) a[0]=0xc000000d;
        else {
            U k=0;
            while (k<GFX_ADAPTERS && gfx_open[k]) k++;
            if (k==GFX_ADAPTERS) { a[0]=0xc000009a; return 1; }
            gfx_open[k]=1;
            WORD(p+8)=GFX_HANDLE+1+k;
            a[0]=0;
        }
        return 1;
    }
    if (!strcmp(n,"D3DKMTOpenAdapterFromDeviceName")) {
        if (!writable(p,16)) { a[0]=0xc0000005; return 1; }
        U ptr=WORD(p),k=0;
        char name[261];
        for (; k<260 && readable(ptr+2*k,2); ++k) {
            U c=u16(PTR(ptr+2*k));
            if (!c) break;
            name[k]=c<128?c:'?';
        }
        name[k]=0;
        fprintf(stderr,"display open name=%s\n",name);
        if (strcmp(name,"\\\\.\\DISPLAY1") || !readable(ptr+2*k,2)) a[0]=0xc000000d;
        else {
            k=0;
            while (k<GFX_ADAPTERS && gfx_open[k]) k++;
            if (k==GFX_ADAPTERS) { a[0]=0xc000009a; return 1; }
            gfx_open[k]=1;
            WORD(p+4)=GFX_HANDLE+1+k; WORD(p+8)=1; WORD(p+12)=0;
            a[0]=0;
        }
        return 1;
    }
    if (!strcmp(n,"D3DKMTEnumAdapters")) {
        /* NumAdapters, then 16 entries of {handle, LUID, sources, precise}. */
        if (!writable(p,4+16*20)) { a[0]=0xc0000005; return 1; }
        U k=0;
        while (k<GFX_ADAPTERS && gfx_open[k]) k++;
        if (k==GFX_ADAPTERS) { a[0]=0xc000009a; return 1; }
        gfx_open[k]=1;
        memset(PTR(p),0,4+16*20);
        WORD(p)=1; WORD(p+4)=GFX_HANDLE+1+k; WORD(p+8)=1; WORD(p+16)=1;
        a[0]=0;
    } else if (!strcmp(n,"D3DKMTCloseAdapter")) {
        if (!readable(p,4)) a[0]=0xc0000005;
        else if (!gfx_adapter(WORD(p))) a[0]=0xc000000d;
        else { gfx_open[WORD(p)-GFX_HANDLE-1]=0; a[0]=0; }
    } else if (!strcmp(n,"D3DKMTGetDisplayModeList")) {
        /* {hAdapter, VidPnSourceId, pModeList, ModeCount}; RM820 uses 11 words per mode. */
        if (!writable(p,16)) { a[0]=0xc0000005; return 1; }
        U list=WORD(p+8);
        if (!gfx_adapter(WORD(p)) || WORD(p+4)) a[0]=0xc000000d;
        else if (!list) { WORD(p+12)=1; a[0]=0; }
        else if (!WORD(p+12)) a[0]=0xc0000023;
        else if (!writable(list,44)) a[0]=0xc0000005;
        else {
            /* A8R8G8B8, 60 Hz, progressive, identity rotation. */
            U mode[11]={GFX_WIDTH,GFX_HEIGHT,21,60,60,1,1,1,1,1,0};
            memcpy(PTR(list),mode,sizeof mode);
            WORD(p+12)=1; a[0]=0;
        }
    } else if (!strcmp(n,"D3DKMTCreateDevice")) {
        /* {hAdapter, Flags, hDevice, three legacy buffer pointer/size pairs}. */
        if (!writable(p,36)) a[0]=0xc0000005;
        else if (!gfx_adapter(WORD(p)) || (WORD(p+4)&~2u)) a[0]=0xc000000d;
        else if (gfx_device_open) a[0]=0xc000009a;
        else { fprintf(stderr,"display device flags=%x\n",WORD(p+4)); gfx_device_open=1; WORD(p+8)=GFX_DEVICE; memset(PTR(p+12),0,24); a[0]=0; }
    } else if (!strcmp(n,"D3DKMTDestroyDevice")) {
        if (!readable(p,4)) a[0]=0xc0000005;
        else if (!gfx_device_open || WORD(p)!=GFX_DEVICE) a[0]=0xc000000d;
        else {
            if (umd_log_n_va && umd_log_va && readable(umd_log_n_va,4)) {
                U n=WORD(umd_log_n_va); if (n>32) n=32;
                if (n && readable(umd_log_va,8*n)) {
                    fprintf(stderr,"wp8umd calls(%u):",n);
                    for (U i=0;i<n;i++) fprintf(stderr," %x(%x)",WORD(umd_log_va+8*i),WORD(umd_log_va+8*i+4));
                    fprintf(stderr,"\n");
                }
            }
            umd_log_n_va=umd_log_va=0;
            for (U k=0;k<GFX_ALLOCS;k++) if (gfx_alloc[k].used) gfx_free(k);
            for (U k=0;k<64;k++) gfx_release_sync(k);
            for (U k=0;k<8;k++) if (gfx_queue[k]) gfx_drop_queue(k);
            gfx_device_open=0; a[0]=0;
        }
    } else if (!strcmp(n,"D3DKMTCreateSynchronizationObject2")) {
        // ARMNT gdi32 translates the older mutex/semaphore call to this layout.
        if (!writable(p,92)) a[0]=0xc0000005;
        else if (!gfx_device_open || WORD(p)!=GFX_DEVICE) a[0]=0xc000000d;
        else {
            U type=WORD(p+8),limit=type==1?1:WORD(p+16),count=WORD(p+(type==1?16:20)),k=0;
            fprintf(stderr,"display sync type=%u count=%u limit=%u flags=%x\n",type,count,limit,WORD(p+12));
            while (k<64 && gfx_sync[k].type) k++;
            if (type==3 && WORD(p+12)==1) {
                if (k==64 || !gfx_export_fence(k)) a[0]=0xc000009a;
                else {
                    gfx_sync[k].type=3;
                    WORD(p+80)=gfx_sync[k].shared;
                    WORD(p+88)=GFX_SYNC+k;
                    a[0]=0;
                }
            } else if (WORD(p+12) || (type!=1 && type!=2)) a[0]=0xc00000bb;
            else if (!limit || count>limit) a[0]=0xc000000d;
            else if (k==64) a[0]=0xc000009a;
            else {
                gfx_sync[k].type=type; gfx_sync[k].count=count; gfx_sync[k].limit=limit;
                WORD(p+88)=GFX_SYNC+k;
                a[0]=0;
            }
        }
    } else if (!strcmp(n,"D3DKMTOpenSynchronizationObject")) {
        if (!writable(p,8)) a[0]=0xc0000005;
        else {
            U id=WORD(p),k=0;
            while (k<64 && gfx_sync[k].type) k++;
            if (!id || __atomic_load_n(&session->shared_fences[id&63],__ATOMIC_ACQUIRE)!=id) a[0]=0xc0000008;
            else if (k==64) a[0]=0xc000009a;
            else {
                gfx_sync[k].type=3; gfx_sync[k].shared=id;
                WORD(p+4)=GFX_SYNC+k; a[0]=0;
            }
        }
    } else if (!strcmp(n,"D3DKMTDestroySynchronizationObject")) {
        if (!readable(p,4)) a[0]=0xc0000005;
        else if (WORD(p)-GFX_SYNC>=64 || !gfx_sync[WORD(p)-GFX_SYNC].type) a[0]=0xc000000d;
        else { gfx_release_sync(WORD(p)-GFX_SYNC); a[0]=0; }
    } else if (!strcmp(n,"D3DKMTCreateContext")) {
        if (!writable(p,64)) a[0]=0xc0000005;
        else if (!gfx_device_open || WORD(p)!=GFX_DEVICE) a[0]=0xc000000d;
        else {
            U k=0;
            while (k<8 && gfx_queue[k]) k++;
            if (k==8) { a[0]=0xc000009a; return 1; }
            fprintf(stderr,"display context node=%u flags=%x private=%u\n",WORD(p+4),WORD(p+12),WORD(p+20));
            U base=GFX_QUEUE_BASE+k*0x100000;
            void *m=mmap(PTR(base),0x100000,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
            if (m!=PTR(base)) { if (m!=MAP_FAILED) munmap(m,0x100000); a[0]=0xc0000017; return 1; }
            gfx_queue[k]=1; gfx_priority[k]=0;
            U fields[]={GFX_CONTEXT+k,base,0x80000,base+0x80000,4096,base+0x90000,8192,base,0};
            memcpy(PTR(p+28),fields,sizeof fields);
            a[0]=0;
        }
    } else if (!strcmp(n,"D3DKMTSetContextInProcessSchedulingPriority") ||
               !strcmp(n,"D3DKMTGetContextInProcessSchedulingPriority")) {
        if (!writable(p,8)) a[0]=0xc0000005;
        else if (WORD(p)-GFX_CONTEXT>=8 || !gfx_queue[WORD(p)-GFX_CONTEXT]) a[0]=0xc000000d;
        else {
            U k=WORD(p)-GFX_CONTEXT;
            if (n[6]=='S') gfx_priority[k]=WORD(p+4);
            else WORD(p+4)=gfx_priority[k];
            a[0]=0;
        }
    } else if (!strcmp(n,"D3DKMTDestroyContext")) {
        if (!readable(p,4)) a[0]=0xc0000005;
        else if (WORD(p)-GFX_CONTEXT>=8 || !gfx_queue[WORD(p)-GFX_CONTEXT]) a[0]=0xc000000d;
        else { gfx_drop_queue(WORD(p)-GFX_CONTEXT); a[0]=0; }
    } else if (!strcmp(n,"D3DKMTCreateAllocation2")) {
        a[0]=gfx_create_allocation(p);
    } else if (!strcmp(n,"D3DKMTQueryResourceInfo") || !strcmp(n,"D3DKMTOpenResource") || !strcmp(n,"D3DKMTOpenResource2")) {
        a[0]=gfx_resource(p,strcmp(n,"D3DKMTQueryResourceInfo")!=0);
    } else if (!strcmp(n,"D3DKMTDestroyAllocation")) {
        /* {hDevice, hResource, phAllocationList, AllocationCount} */
        if (!readable(p,16)) a[0]=0xc0000005;
        else if (!gfx_device_open || WORD(p)!=GFX_DEVICE) a[0]=0xc000000d;
        else {
            U list=WORD(p+8),cnt=WORD(p+12);
            int resource=gfx_index(WORD(p+4));
            if (!cnt && resource>=0) gfx_free(resource);
            if (cnt && (!list || cnt>GFX_ALLOCS || !readable(list,4*cnt))) a[0]=0xc0000005;
            else {
                for (U i=0;i<cnt;i++) {
                    int k=gfx_index(WORD(list+4*i));
                    if (k>=0) gfx_free((U)k);
                }
                a[0]=0;
            }
        }
    } else if (!strcmp(n,"D3DKMTEscape")) {
        /* {hAdapter, hDevice, Type, Flags, pPrivateDriverData, PrivateDriverDataSize, hContext} */
        if (!readable(p,28)) a[0]=0xc0000005;
        else {
            U data=WORD(p+16),len=WORD(p+20);
            if (len==sizeof(Wp8gDraw) && readable(data,sizeof(Wp8gDraw)) && WORD(data)==WP8G_MAGIC && WORD(data+4)==WP8G_OP_DRAW_EX) {
                Wp8gDraw dr; memcpy(&dr,PTR(data),sizeof dr);
                static U umd_draws_ex;
                int kr=gfx_index(dr.rtv_alloc),ks=gfx_index(dr.srv_alloc),kv=gfx_index(dr.vb_alloc),ki=gfx_index(dr.ib_alloc),kc=gfx_index(dr.cb_alloc);
                if (++umd_draws_ex<=45 || !(umd_draws_ex%200)) {
                    fprintf(stderr,"P%u ",generic_pid); fprintf(stderr,"wp8umd draw_ex #%u idx=%u cnt=%u st=%u rtv=%x(%ux%u) srv=%x(%ux%u) vb=%x(st=%u,off=%u) ib=%x(fmt=%u,off=%u) cb=%x vp=(%.0f,%.0f,%.0f,%.0f)\n",
                            umd_draws_ex,dr.indexed,dr.count,dr.start,dr.rtv_alloc,dr.rtv_w,dr.rtv_h,dr.srv_alloc,dr.srv_w,dr.srv_h,
                            dr.vb_alloc,dr.vb_stride,dr.vb_offset,dr.ib_alloc,dr.ib_fmt,dr.ib_offset,dr.cb_alloc,dr.vp[0],dr.vp[1],dr.vp[2],dr.vp[3]);
                    if (kv>=0 && dr.vb_stride>=16 && ki>=0) {
                        U i0=0,i1=1,i2=2,i3=3;
                        if (dr.ib_fmt==57 && dr.ib_offset+((uint64_t)dr.start+4)*2<=gfx_alloc[ki].size) {
                            const uint16_t *ib=(const uint16_t *)PTR(gfx_alloc[ki].base+dr.ib_offset);
                            i0=ib[dr.start]; i1=ib[dr.start+1]; i2=ib[dr.start+2]; i3=ib[dr.start+3];
                        }
                        uint64_t voff=dr.vb_offset+(uint64_t)(U)(i0+dr.base)*dr.vb_stride;
                        if (voff<=gfx_alloc[kv].size && dr.vb_stride<=gfx_alloc[kv].size-voff) {
                            const float *vf=(const float *)PTR(gfx_alloc[kv].base+voff);
                            U nf=dr.vb_stride/4; if (nf>8) nf=8;
                            fprintf(stderr,"  v[%u] (i=%u,%u,%u,%u) col=%08x:",i0,i0,i1,i2,i3,((const U *)vf)[3]);
                            for (U j=0;j<nf;j++) fprintf(stderr," %.3f",vf[j]);
                            fprintf(stderr,"\n");
                        }
                    }
                    if (kc>=0 && gfx_alloc[kc].size>=16) {
                        const float *cf=(const float *)PTR(gfx_alloc[kc].base);
                        fprintf(stderr,"  cb0: %.4f %.4f %.4f %.4f\n",cf[0],cf[1],cf[2],cf[3]);
                    }
                }
                if (kr>=0) gfx_damage[kr].draws++;
                /* UIX emits indexed batches of six indices per rectangle. */
                if (kr>=0 && kv>=0 && dr.rtv_w && dr.rtv_h && dr.vb_stride>=16 && dr.count>=3 && dr.count<=65536 && dr.start<=UINT32_MAX-dr.count && (!dr.indexed || ki>=0))
                for (U first=0;first+3<=dr.count;first+=6) {
                    float minx=1e9f,miny=1e9f,maxx=-1e9f,maxy=-1e9f;
                    float minu=1e9f,minv=1e9f,maxu=-1e9f,maxv=-1e9f;
                    U vcol=0xff000000u;
                    U nvert=dr.count-first>6?6:dr.count-first;
                    float vpw=dr.vp[2]>0.5f?dr.vp[2]:(float)dr.rtv_w;
                    float vph=dr.vp[3]>0.5f?dr.vp[3]:(float)dr.rtv_h;
                    float vpx=dr.vp[0],vpy=dr.vp[1];
                    int valid=1;
                    for (U vi=0;vi<nvert;vi++) {
                        U idx=dr.start+first+vi;
                        if (dr.indexed && ki>=0) {
                            if (dr.ib_fmt==57 && dr.ib_offset+((uint64_t)idx+1)*2<=gfx_alloc[ki].size)
                                idx=((const uint16_t *)PTR(gfx_alloc[ki].base+dr.ib_offset))[idx];
                            else if (dr.ib_fmt==42 && dr.ib_offset+((uint64_t)idx+1)*4<=gfx_alloc[ki].size)
                                idx=((const U *)PTR(gfx_alloc[ki].base+dr.ib_offset))[idx];
                            else { valid=0; break; }
                        }
                        uint64_t voff=dr.vb_offset+(uint64_t)(U)(idx+dr.base)*dr.vb_stride;
                        if (voff>gfx_alloc[kv].size || gfx_alloc[kv].size-voff<(dr.vb_stride>=32?24:16)) { valid=0; break; }
                        const float *vf=(const float *)PTR(gfx_alloc[kv].base+voff);
                        if (vi==0) vcol=((const U *)vf)[3];
                        float x=vf[0],y=vf[1];
                        float u=(dr.vb_stride>=24)?vf[dr.vb_stride>=32?4:2]:0.f;
                        float v=(dr.vb_stride>=24)?vf[dr.vb_stride>=32?5:3]:0.f;
                        if (x<minx) minx=x; if (x>maxx) maxx=x;
                        if (y<miny) miny=y; if (y>maxy) maxy=y;
                        if (u<minu) minu=u; if (u>maxu) maxu=u;
                        if (v<minv) minv=v; if (v>maxv) maxv=v;
                    }
                    if (valid && maxx>minx && maxy>miny) {
                        if (umd_draws_ex<=45 || !(umd_draws_ex%200))
                            fprintf(stderr,"P%u quad %u box %.1f %.1f %.1f %.1f uv %.2f %.2f %.2f %.2f\n",generic_pid,umd_draws_ex,minx,miny,maxx,maxy,minu,minv,maxu,maxv);
                        /* Map NDC [-1,1] to pixel space if coordinates are normalized; otherwise treat as pixel space. */
                        float x0=minx,x1=maxx,y0=miny,y1=maxy;
                        if (minx>=-1.05f && maxx<=1.05f && miny>=-1.05f && maxy<=1.05f) {
                            x0=vpx+(minx*0.5f+0.5f)*vpw; x1=vpx+(maxx*0.5f+0.5f)*vpw;
                            y0=vpy+(0.5f-maxy*0.5f)*vph; y1=vpy+(0.5f-miny*0.5f)*vph;
                        }
                        int ix0=(int)x0,iy0=(int)y0,ix1=(int)x1,iy1=(int)y1;
                        if (ix0<0) ix0=0; if (iy0<0) iy0=0;
                        if (ix1>(int)dr.rtv_w) ix1=(int)dr.rtv_w;
                        if (iy1>(int)dr.rtv_h) iy1=(int)dr.rtv_h;
                        U *dst=(U *)PTR(gfx_alloc[kr].base);
                        gfx_damaged(kr,ix0,iy0,ix1,iy1);
                        int has_uv=(maxu>minu+1e-4f && maxv>minv+1e-4f);
                        const U *src=(ks>=0 && dr.srv_w && dr.srv_h && has_uv)?(const U *)PTR(gfx_alloc[ks].base):NULL;
                        if (src && gfx_alloc[ks].export_id && dr.srv_w==GFX_WIDTH && dr.srv_h==GFX_HEIGHT &&
                            gfx_alloc[ks].size>=GFX_PIXELS*4 && dr.rtv_w==GFX_WIDTH && dr.rtv_h==GFX_HEIGHT)
                            src=gfx_client_source(gfx_alloc[ks].export_id,src);
                        /* Use PS constant buffer 0 float4 RGBA for solid-color quads when bound. */
                        U solid=(vcol&0xff00ff00u)|((vcol&0xffu)<<16)|((vcol>>16)&0xffu);
                        if (!src && kc>=0 && gfx_alloc[kc].size>=16) {
                            const float *cf=(const float *)PTR(gfx_alloc[kc].base);
                            U cr=cf[0]<=0.f?0:cf[0]>=1.f?255:(U)(cf[0]*255.f+0.5f);
                            U cg=cf[1]<=0.f?0:cf[1]>=1.f?255:(U)(cf[1]*255.f+0.5f);
                            U cb_=cf[2]<=0.f?0:cf[2]>=1.f?255:(U)(cf[2]*255.f+0.5f);
                            U ca=cf[3]<=0.f?0:cf[3]>=1.f?255:(U)(cf[3]*255.f+0.5f);
                            solid=(ca<<24)|(cr<<16)|(cg<<8)|cb_;
                        }
                        float dx=(x1>x0)?(x1-x0):1.f,dy=(y1>y0)?(y1-y0):1.f;
                        for (int py=iy0;py<iy1;py++) {
                            if ((U)py*dr.rtv_w+dr.rtv_w>gfx_alloc[kr].size/4) break;
                            float ty=((float)py-y0)/dy;
                            U sy=src?(U)((minv+ty*(maxv-minv))*(float)dr.srv_h):0;
                            if (src && sy>=dr.srv_h) sy=dr.srv_h-1;
                            for (int px=ix0;px<ix1;px++) {
                                U spx=solid;
                                if (src) {
                                    float tx=((float)px-x0)/dx;
                                    U sx=(U)((minu+tx*(maxu-minu))*(float)dr.srv_w);
                                    if (sx>=dr.srv_w) sx=dr.srv_w-1;
                                    if (sy*dr.srv_w+sx<gfx_alloc[ks].size/4) spx=src[sy*dr.srv_w+sx];
                                }
                                U sa=((spx>>24)*(vcol>>24)+127)/255;
                                if (sa==255) dst[(U)py*dr.rtv_w+(U)px]=spx;
                                else if (sa>0) {
                                    U dpx=dst[(U)py*dr.rtv_w+(U)px],ia=255-sa;
                                    U rb=(((spx&0xff00ffu)*sa+(dpx&0xff00ffu)*ia)>>8)&0xff00ffu;
                                    U g=(((spx&0x00ff00u)*sa+(dpx&0x00ff00u)*ia)>>8)&0x00ff00u;
                                    dst[(U)py*dr.rtv_w+(U)px]=(0xffu<<24)|rb|g;
                                }
                            }
                        }
                    }
                }
                if (kr>=0 && gfx_alloc[kr].import_id && dr.rtv_w==GFX_WIDTH && dr.rtv_h==GFX_HEIGHT &&
                    gfx_alloc[kr].size>=GFX_PIXELS*4) pending_import=gfx_alloc[kr].import_id;
                /* An opt-in diagnostic surface, separate from MobileUI presents. */
                if (kr>=0 && dr.rtv_w==GFX_WIDTH && dr.rtv_h==GFX_HEIGHT &&
                    gfx_alloc[kr].size>=GFX_PIXELS*4 && generic_image &&
                    !strcasecmp(generic_image,"Programs\\OOBE\\oobe.exe") && getenv("WP8_CLIENT_FB")) {
                    GfxFrame *client=gfx_framebuffer();
                    if (client) {
                        memcpy(client->pixels,PTR(gfx_alloc[kr].base),GFX_PIXELS*4);
                        U draw=__atomic_add_fetch(&client->frames,1,__ATOMIC_RELEASE);
                        if (draw<=32) fprintf(stderr,"P%u OOBE surface draw=%u count=%u\n",generic_pid,draw,dr.count);
                    }
                }
            } else if (len==sizeof(Wp8gEsc) && readable(data,sizeof(Wp8gEsc)) && WORD(data)==WP8G_MAGIC) {
                Wp8gEsc esc; memcpy(&esc,PTR(data),sizeof esc);
                static U umd_draws,umd_clears,umd_res,umd_presents;
                if (esc.op==WP8G_OP_PING) {
                    umd_log_n_va=esc.d; umd_log_va=esc.e;
                    fprintf(stderr,"wp8umd ping iface=%x ver=%x flags=%x\n",esc.a,esc.b,esc.c);
                } else if (esc.op==WP8G_OP_CREATE_RES) {
                    if (++umd_res<=32)
                        fprintf(stderr,"wp8umd create_res #%u id=%u alloc=%x %ux%u fmt=%u bind=%x\n",umd_res,esc.a,esc.b,esc.c,esc.d,esc.e,esc.f);
                } else if (esc.op==WP8G_OP_CLEAR_RTV) {
                    int k=gfx_index(esc.b);
                    if (k>=0) {
                        U npix=esc.d*esc.e;
                        if (npix>gfx_alloc[k].size/4) npix=gfx_alloc[k].size/4;
                        U *px=(U *)PTR(gfx_alloc[k].base);
                        for (U i=0;i<npix;i++) px[i]=esc.c;
                        gfx_damage[k].clears++;
                    }
                    if (++umd_clears<=16)
                        fprintf(stderr,"wp8umd clear_rtv #%u id=%u alloc=%x bgra=%08x %ux%u k=%d\n",umd_clears,esc.a,esc.b,esc.c,esc.d,esc.e,k);
                } else if (esc.op==WP8G_OP_COPY_BOX) {
                    int kd=gfx_index(esc.a),ks=gfx_index(esc.b);
                    U dp=esc.e&65535,sp=esc.e>>16,bytes=esc.f&65535,rows=esc.f>>16;
                    if (kd>=0 && ks>=0 && rows && bytes && bytes<=dp && bytes<=sp &&
                        (uint64_t)esc.c+(rows-1)*dp+bytes<=gfx_alloc[kd].size &&
                        (uint64_t)esc.d+(rows-1)*sp+bytes<=gfx_alloc[ks].size) {
                        static U copies;
                        if (++copies<=24 || (rows==GFX_HEIGHT && bytes==GFX_WIDTH*4)) fprintf(stderr,"P%u copy box %x <- %x bytes=%u rows=%u\n",generic_pid,esc.a,esc.b,bytes,rows);
                        gfx_damage[kd].copies++;
                        const B *source=PTR(gfx_alloc[ks].base);
                        if (!esc.d && sp==GFX_WIDTH*4 && bytes==sp && rows==GFX_HEIGHT && gfx_alloc[ks].export_id)
                            source=(const B *)gfx_client_source(gfx_alloc[ks].export_id,(const U *)source);
                        for (U j=0;j<rows;j++) {
                            U row=kd==ks && esc.c>esc.d?rows-1-j:j;
                            memmove(PTR(gfx_alloc[kd].base+esc.c+row*dp),source+esc.d+row*sp,bytes);
                        }
                    }
                } else if (esc.op==WP8G_OP_COPY_RES) {
                    int kd=gfx_index(esc.a),ks=gfx_index(esc.b);
                    if (kd>=0 && ks>=0) {
                        U nb=esc.c;
                        if (nb>gfx_alloc[kd].size) nb=gfx_alloc[kd].size;
                        if (nb>gfx_alloc[ks].size) nb=gfx_alloc[ks].size;
                        const U *source=(const U *)PTR(gfx_alloc[ks].base);
                        if (nb==GFX_PIXELS*4 && gfx_alloc[ks].export_id) {
                            static U copies;
                            if (++copies<=12) fprintf(stderr,"P%u copy resource %x <- %x slot=%u\n",generic_pid,esc.a,esc.b,gfx_alloc[ks].export_id-1);
                            source=gfx_client_source(gfx_alloc[ks].export_id,source);
                        }
                        memmove(PTR(gfx_alloc[kd].base),source,nb);
                        gfx_damage[kd].copies++;
                    }
                } else if (esc.op==WP8G_OP_DRAW) {
                    if (++umd_draws<=16)
                        fprintf(stderr,"wp8umd draw #%u indexed=%u count=%u start=%u a=%u rtv=%x\n",umd_draws,esc.a,esc.b,esc.c,esc.d,esc.e);
                } else if (esc.op==WP8G_OP_FLUSH) {
                    if (esc.a) fprintf(stderr,"wp8umd trace tag=%x a=%x b=%x c=%x\n",esc.a,esc.b,esc.c,esc.d);
                } else if (esc.op==WP8G_OP_PRESENT) {
                    int k=gfx_index(esc.b);
                    /* D3DKMTPresent publishes the completed flip once. */
                    if (++umd_presents<=16)
                        fprintf(stderr,"wp8umd present #%u id=%u alloc=%x %ux%u flags=%x k=%d\n",umd_presents,esc.a,esc.b,esc.c,esc.d,esc.e,k);
                }
            }
            a[0]=0;
        }
    } else if (!strcmp(n,"D3DKMTLock")) {
        /* pData is at +20 of the 40-byte structure. */
        if (!writable(p,40)) a[0]=0xc0000005;
        else {
            int k=gfx_index(WORD(p+4));
            if (!gfx_device_open || WORD(p)!=GFX_DEVICE || k<0) a[0]=0xc000000d;
            else { gfx_alloc[k].locked++; WORD(p+20)=gfx_alloc[k].base; a[0]=0; }
        }
    } else if (!strcmp(n,"D3DKMTSetVidPnSourceOwner") || !strcmp(n,"D3DKMTSetVidPnSourceOwner1")) {
        if (!readable(p,20)) a[0]=0xc0000005;
        else if (!gfx_device_open || WORD(p)!=GFX_DEVICE) a[0]=0xc000000d;
        else a[0]=0;
    } else if (!strcmp(n,"D3DKMTWaitForVerticalBlankEvent") ||
               !strcmp(n,"D3DKMTWaitForVerticalBlankEvent2")) {
        if (!readable(p,8)) a[0]=0xc0000005;
        else {
            gfx_vblank_count++;
            gfx_vblank_qpc=gfx_qpc_now();
            sy_wait[current]=(typeof(sy_wait[0])){.timed=1,.deadline=sy_deadline(-166667LL)};
            threads[current].state=WAIT_SYNC;
            a[0]=0;
        }
    } else if (!strcmp(n,"D3DKMTReclaimAllocations")) {
        if (!readable(p,20)) a[0]=0xc0000005;
        else {
            U disc=WORD(p+12),cnt=WORD(p+16);
            if (disc && cnt && cnt<=GFX_ALLOCS && writable(disc,4*cnt)) memset(PTR(disc),0,4*cnt);
            a[0]=0;
        }
    } else if (!strcmp(n,"D3DKMTOfferAllocations") ||
               !strcmp(n,"D3DKMTCheckVidPnExclusiveOwnership") ||
               !strcmp(n,"D3DKMTSetDisplayMode") ||
               !strcmp(n,"D3DKMTCheckOcclusion") ||
               !strcmp(n,"D3DKMTCheckMonitorPowerState") ||
               !strcmp(n,"D3DKMTSetQueuedLimit") ||
               !strcmp(n,"D3DKMTPinDirectFlipResources") ||
               !strcmp(n,"D3DKMTUnpinDirectFlipResources") ||
               !strcmp(n,"D3DKMTCheckSharedResourceAccess") ||
               !strcmp(n,"D3DKMTConfigureSharedResource") ||
               !strcmp(n,"D3DKMTSetAllocationPriority") ||
               !strcmp(n,"D3DKMTSetGammaRamp") ||
               !strcmp(n,"D3DKMTWaitForSynchronizationObject2") ||
               !strcmp(n,"D3DKMTSignalSynchronizationObject2")) {
        if (!readable(p,8)) a[0]=0xc0000005;
        else {
            if (!strcmp(n,"D3DKMTSignalSynchronizationObject2")) gfx_submit_client();
            a[0]=0;
        }
    } else if (!strcmp(n,"D3DKMTRender")) {
        if (!writable(p,44)) a[0]=0xc0000005;
        else {
            U k=WORD(p)-GFX_CONTEXT;
            if (k>=8 || !gfx_queue[k]) a[0]=0xc000000d;
            else {
                U base=GFX_QUEUE_BASE+k*0x100000;
                U out[]={base,0x80000,base+0x80000,4096,base+0x90000,8192};
                memcpy(PTR(p+20),out,sizeof out);
                a[0]=0;
            }
        }
    } else if (!strcmp(n,"D3DKMTGetScanLine")) {
        if (!writable(p,16)) a[0]=0xc0000005;
        else { WORD(p+8)=1; WORD(p+12)=0; a[0]=0; }
    } else if (!strcmp(n,"D3DKMTGetDeviceState")) {
        if (!writable(p,16)) a[0]=0xc0000005;
        else {
            U st=WORD(p+4);
            static U ds_log;
            if (++ds_log<=8) fprintf(stderr,"gfx get_device_state #%u st=%u src=%u pres=%u vbl=%u\n",ds_log,st,WORD(p+8),gfx_present_count,gfx_vblank_count);
            if (st==1) {
                WORD(p+8)=1; /* D3DKMT_DEVICEEXECUTION_ACTIVE */
            } else if (st==2 || st==4) {
                /* ARMNT aligns the stats containing LARGE_INTEGER to eight
                   bytes. SyncRefreshCount and SyncQPCTime describe the latest
                   refresh, even when the last flip was many blanks ago. */
                if (!writable(p,48)) { a[0]=0xc0000005; return 1; }
                U refresh=gfx_vblank_count+1;
                uint64_t qpc=gfx_qpc_now();
                WORD(p+16)=gfx_present_count;
                WORD(p+20)=gfx_present_refresh;
                WORD(p+24)=refresh;
                WORD(p+28)=0;
                memcpy(PTR(p+32),&qpc,8);
                memset(PTR(p+40),0,8);
            } else {
                memset(PTR(p+8),0,8);
            }
            a[0]=0;
        }
    } else if (!strcmp(n,"D3DKMTUnlock")) {
        /* {hDevice, NumAllocations, phAllocations} */
        if (!readable(p,12)) a[0]=0xc0000005;
        else if (!gfx_device_open || WORD(p)!=GFX_DEVICE || WORD(p+4)!=1) a[0]=0xc000000d;
        else if (!readable(WORD(p+8),4)) a[0]=0xc0000005;
        else {
            int k=gfx_index(WORD(WORD(p+8)));
            if (k<0 || !gfx_alloc[k].locked) a[0]=0xc000000d; else { gfx_alloc[k].locked--; a[0]=0; }
        }
    } else if (!strcmp(n,"D3DKMTPresent")) {
        a[0]=gfx_present(p);
    } else return 0;
    return 1;
}



