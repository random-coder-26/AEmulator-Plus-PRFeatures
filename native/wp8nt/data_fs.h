/* Host-backed writable C:\Data\ overlay filesystem for --boot-ui mode.
 * Reuses WinDroid's host-backed Data partition design so ESENT.dll
 * (PacManService pacman.edb, UserDataService, ExecutionManager) can
 * create, read, write, rename, and truncate database/log files across
 * guest processes sharing session->data_root. */
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#define DATA_HANDLE_BASE 0x16000u
#define DATA_MAX_HANDLES 256u

typedef struct {
    int fd,is_dir,del_on_close,iocp_port;
    U access,opts,iocp_key,skip_flags;
    uint64_t pos;
    DIR *dirp;
    int dir_started;
    char dir_pat[256];
    char host_path[512];
    char guest_rel[512]; /* relative to Data\, backslash-separated */
} DataHandle;

static DataHandle data_handles[DATA_MAX_HANDLES];
/* Handle table and open file objects have independent lifetimes. */
static U data_refs[DATA_MAX_HANDLES],data_slots[DATA_MAX_HANDLES];

static DataHandle *data_get(U h) {
    if ((h&3) || h<DATA_HANDLE_BASE) return NULL;
    U i=(h-DATA_HANDLE_BASE)/4;
    if (i>=DATA_MAX_HANDLES || !data_slots[i]) return NULL;
    return data_handles+data_slots[i]-1;
}

static void data_fs_init_table(void) {
    static int done;
    if (done) return;
    done=1;
    for (U i=0;i<DATA_MAX_HANDLES;i++) data_handles[i].fd=-1;
}

static uint64_t data_unix_to_ft(time_t t) {
    return t>0?(uint64_t)t*10000000ULL+116444736000000000ULL:130000000000000000ULL;
}

/* Case-insensitive path resolution under session->data_root.
 * Returns 0 on success (host_out filled). Rejects ".." components. */
static int data_resolve(const char *rel,char *host_out,size_t cap,int create_leaf) {
    if (!session->data_root[0]) return -1;
    char cur[512];
    if (snprintf(cur,sizeof cur,"%s",session->data_root)>=(int)sizeof cur) return -1;
    char copy[512];
    if (snprintf(copy,sizeof copy,"%s",rel)>=(int)sizeof copy) return -1;
    char *p=copy;
    while (*p=='\\' || *p=='/') p++;
    while (*p) {
        char *sep=p;
        while (*sep && *sep!='\\' && *sep!='/') sep++;
        int last=!*sep;
        if (*sep) { *sep=0; sep++; while (*sep=='\\' || *sep=='/') sep++; if (!*sep) last=1; }
        if (!*p || !strcmp(p,".")) { p=sep; continue; }
        if (!strcmp(p,"..")) return -1;
        char next[512];
        if (snprintf(next,sizeof next,"%s/%s",cur,p)>=(int)sizeof next) return -1;
        struct stat st;
        if (!stat(next,&st)) {
            snprintf(cur,sizeof cur,"%s",next);
            p=sep; continue;
        }
        /* Case-insensitive scan of cur */
        DIR *d=opendir(cur);
        int found=0;
        if (d) {
            struct dirent *e;
            while ((e=readdir(d))) {
                if (!strcasecmp(e->d_name,p)) {
                    if (snprintf(next,sizeof next,"%s/%s",cur,e->d_name)<(int)sizeof next) {
                        snprintf(cur,sizeof cur,"%s",next);
                        found=1;
                    }
                    break;
                }
            }
            closedir(d);
        }
        if (!found) {
            if (!last || !create_leaf) return -1;
            if (snprintf(cur,sizeof cur,"%s",next)>=(int)sizeof cur) return -1;
        }
        p=sep;
    }
    if (snprintf(host_out,cap,"%s",cur)>=(int)cap) return -1;
    return 0;
}

/* Extract path relative to C:\Data\. Returns 1 if under C:\Data\..., 0 otherwise. */
static int data_extract_rel(U root_h,const char *path,char *rel_out,size_t cap) {
    if (root_h) {
        DataHandle *rh=data_get(root_h);
        if (!rh) return 0;
        while (*path=='\\' || *path=='/') path++;
        if (!*path) snprintf(rel_out,cap,"%s",rh->guest_rel);
        else if (rh->guest_rel[0]) snprintf(rel_out,cap,"%s\\%s",rh->guest_rel,path);
        else snprintf(rel_out,cap,"%s",path);
        return 1;
    }
    const char *sub=NULL;
    if (!strncasecmp(path,"\\??\\C:\\Data\\",12)) sub=path+12;
    else if (!strncasecmp(path,"\\Device\\HarddiskVolume1\\Data\\",29)) sub=path+29;
    else if (!strncasecmp(path,"\\??\\U:\\",7)) sub=path+7;
    else return 0;
    while (*sub=='\\' || *sub=='/') sub++;
    snprintf(rel_out,cap,"%s",sub);
    /* Trim trailing slashes */
    size_t n=strlen(rel_out);
    while (n && (rel_out[n-1]=='\\' || rel_out[n-1]=='/')) rel_out[--n]=0;
    if (!rel_out[0]) return 0; /* let \??\C:\Data\ fall through to reparse point 0x980 */
    return 1;
}

static void data_mkdirs_rel(const char *rel) {
    char cur[512],copy[512];
    snprintf(cur,sizeof cur,"%s",session->data_root);
    snprintf(copy,sizeof copy,"%s",rel);
    char *save=NULL;
    for (char *part=strtok_r(copy,"\\/",&save);part;part=strtok_r(NULL,"\\/",&save)) {
        if (!strcmp(part,".") || !strcmp(part,"..")) continue;
        size_t l=strlen(cur);
        if (l+1+strlen(part)>=sizeof cur) return;
        cur[l]='/'; strcpy(cur+l+1,part);
        mkdir(cur,0755);
    }
}

static void data_seed_skeleton(void) {
    if (!session->data_root[0]) return;
    mkdir(session->data_root,0755);
    static const char *dirs[]={
        "Users\\Default\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs\\System Tools",
        "Users\\System",
        "SharedData\\Sru",
        "SharedData\\ServiceProfiles",
        "SystemData\\NonETWLogs",
        "ProgramData\\Microsoft\\Vault",
        "ProgramData\\Microsoft\\DRM\\Server",
        "ProgramData\\Microsoft\\MF",
    };
    for (U i=0;i<sizeof dirs/sizeof dirs[0];i++) data_mkdirs_rel(dirs[i]);
}

static void data_fill_basic(const struct stat *st,U out) {
    uint64_t ct=data_unix_to_ft(st->st_ctime);
    uint64_t at=data_unix_to_ft(st->st_atime);
    uint64_t mt=data_unix_to_ft(st->st_mtime);
    memset(PTR(out),0,40);
    memcpy(PTR(out),&ct,8);
    memcpy(PTR(out+8),&at,8);
    memcpy(PTR(out+16),&mt,8);
    memcpy(PTR(out+24),&mt,8);
    WORD(out+32)=S_ISDIR(st->st_mode)?0x10u:0x20u;
}

static void data_fill_standard(const struct stat *st,int del_pending,U out) {
    uint64_t sz=S_ISDIR(st->st_mode)?0:(uint64_t)st->st_size;
    uint64_t al=(sz+4095)&~4095ULL;
    memset(PTR(out),0,24);
    memcpy(PTR(out),&al,8);
    memcpy(PTR(out+8),&sz,8);
    WORD(out+16)=(U)(st->st_nlink?st->st_nlink:1);
    PTR(out)[20]=del_pending?1:0;
    PTR(out)[21]=S_ISDIR(st->st_mode)?1:0;
}

static int data_check_buf(U addr,U len,int writing) {
    for (U done=0;done<len;) {
        U step=len-done>4096u?4096u:len-done;
        if (!(writing?readable(addr+done,step):writable(addr+done,step))) return 0;
        done+=step;
    }
    return 1;
}

static int data_fs_call(const char *n,U *a) {
    if (!session->launch_ui || !session->data_root[0]) return 0;
    data_fs_init_table();
    U sp=a[13];

    /* NtQueryAttributesFile / NtQueryFullAttributesFile */
    if ((!strcmp(n,"NtQueryAttributesFile") || !strcmp(n,"NtQueryFullAttributesFile")) && readable(a[0],24)) {
        char path[512],rel[512],host[512];
        if (!guest_name(WORD(a[0]+8),path)) return 0;
        if (!data_extract_rel(WORD(a[0]+4),path,rel,sizeof rel)) return 0;
        U need=!strcmp(n,"NtQueryFullAttributesFile")?56:40;
        if (!writable(a[1],need)) { a[0]=0xc0000005; return 1; }
        struct stat st;
        if (data_resolve(rel,host,sizeof host,0) || stat(host,&st)) {
            a[0]=0xc0000034; return 1;
        }
        memset(PTR(a[1]),0,need);
        if (need==40) data_fill_basic(&st,a[1]);
        else {
            uint64_t ct=data_unix_to_ft(st.st_ctime),at=data_unix_to_ft(st.st_atime),mt=data_unix_to_ft(st.st_mtime);
            uint64_t sz=S_ISDIR(st.st_mode)?0:(uint64_t)st.st_size,al=(sz+4095)&~4095ULL;
            memcpy(PTR(a[1]),&ct,8); memcpy(PTR(a[1]+8),&at,8);
            memcpy(PTR(a[1]+16),&mt,8); memcpy(PTR(a[1]+24),&mt,8);
            memcpy(PTR(a[1]+32),&al,8); memcpy(PTR(a[1]+40),&sz,8);
            WORD(a[1]+48)=S_ISDIR(st.st_mode)?0x10u:0x20u;
        }
        a[0]=0; return 1;
    }

    /* NtCreateFile / NtOpenFile */
    int is_create=!strcmp(n,"NtCreateFile"),is_open=!strcmp(n,"NtOpenFile");
    if ((is_create || is_open) && readable(a[2],24)) {
        char path[512],rel[512],host[512];
        if (!guest_name(WORD(a[2]+8),path)) return 0;
        // GetDiskFreeSpace on the mounted volume opens the mount point
        // for synchronization only. Keep reparse point opens in process.h.
        if (is_open && a[1]==0x100000 && !WORD(a[2]+4) && !strcasecmp(path,"\\??\\C:\\Data"))
            rel[0]=0;
        else if (!data_extract_rel(WORD(a[2]+4),path,rel,sizeof rel)) return 0;
        if (!writable(a[0],4) || !writable(a[3],8)) { a[0]=0xc0000005; return 1; }
        U disp=1,opts=0;
        if (is_create) {
            if (!readable(sp,20)) { a[0]=0xc0000005; return 1; }
            disp=WORD(sp+12); opts=WORD(sp+16);
        } else {
            if (!readable(sp,8)) { a[0]=0xc0000005; return 1; }
            opts=WORD(sp+4);
        }
        U slot=0;
        while (slot<DATA_MAX_HANDLES && data_slots[slot]) slot++;
        if (slot==DATA_MAX_HANDLES) { WORD(a[3])=a[0]=0xc000009a; WORD(a[3]+4)=0; return 1; }

        int want_dir=!!(opts&1),non_dir=!!(opts&0x40);
        int can_create=(disp==0 || disp==2 || disp==3 || disp==5);
        int existed=0;
        struct stat st;
        if (!data_resolve(rel,host,sizeof host,0) && !stat(host,&st)) existed=1;
        else if (!can_create) {
            WORD(a[3])=a[0]=0xc0000034; WORD(a[3]+4)=0; return 1;
        } else if (data_resolve(rel,host,sizeof host,1)) {
            WORD(a[3])=a[0]=0xc000003a; WORD(a[3]+4)=0; return 1;
        }

        if (existed && disp==2) { WORD(a[3])=a[0]=0xc0000035; WORD(a[3]+4)=4; return 1; }
        if (existed && want_dir && !S_ISDIR(st.st_mode)) { WORD(a[3])=a[0]=0xc0000103; WORD(a[3]+4)=0; return 1; }
        if (existed && non_dir && S_ISDIR(st.st_mode)) { WORD(a[3])=a[0]=0xc00000ba; WORD(a[3]+4)=0; return 1; }

        int fd=-1,is_dir=existed?S_ISDIR(st.st_mode):want_dir;
        U info=1; /* FILE_OPENED */
        if (is_dir) {
            if (!existed) {
                if (mkdir(host,0755) && errno!=EEXIST) {
                    WORD(a[3])=a[0]=(errno==ENOENT)?0xc000003a:0xc0000022; WORD(a[3]+4)=0; return 1;
                }
                info=2; /* FILE_CREATED */
            }
            fd=open(host,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        } else {
            int flags=O_RDWR|O_CLOEXEC;
            if (!existed) { flags|=O_CREAT; info=2; }
            else if (disp==0) { flags|=O_TRUNC; info=0; }
            else if (disp==4 || disp==5) { flags|=O_TRUNC; info=3; }
            fd=open(host,flags,0644);
            if (fd<0 && (errno==EACCES || errno==EROFS)) fd=open(host,O_RDONLY|O_CLOEXEC);
        }
        if (fd<0) {
            WORD(a[3])=a[0]=(errno==ENOENT)?0xc0000034:0xc0000022; WORD(a[3]+4)=0; return 1;
        }
        U file=0;
        while (file<DATA_MAX_HANDLES && data_refs[file]) file++;
        check(file<DATA_MAX_HANDLES,"data file accounting");
        data_slots[slot]=file+1;
        data_refs[file]=1;
        DataHandle *h=data_handles+file;
        memset(h,0,sizeof *h);
        h->fd=fd; h->is_dir=is_dir; h->del_on_close=!!(opts&0x1000); h->iocp_port=-1;
        h->access=a[1]; h->opts=opts;
        snprintf(h->host_path,sizeof h->host_path,"%s",host);
        snprintf(h->guest_rel,sizeof h->guest_rel,"%s",rel);
        WORD(a[0])=DATA_HANDLE_BASE+4*slot;
        WORD(a[3])=0; WORD(a[3]+4)=info;
        a[0]=0; return 1;
    }

    /* NtCreateSection on a C:\Data\ file handle */
    if (!strcmp(n,"NtCreateSection") && readable(sp,12)) {
        DataHandle *h=data_get(WORD(sp+8));
        if (!h || h->is_dir) return 0;
        if (WORD(sp+4)&0x1000000) return image_call(n,a);
        if (!writable(a[0],4)) { a[0]=0xc0000005; return 1; }
        struct stat st;
        if (fstat(h->fd,&st)) { a[0]=0xc0000001; return 1; }
        U len=(U)st.st_size;
        if (a[3] && readable(a[3],8) && WORD(a[3])>len) {
            len=WORD(a[3]);
            if (ftruncate(h->fd,len)) { a[0]=0xc000007f; return 1; }
        }
        if (!len) { a[0]=0xc0000011; return 1; }
        U sz=(len+4095u)&~4095u;
        int nfd=dup(h->fd);
        if (nfd<0) { a[0]=0xc000009a; return 1; }
        U slot=section_slot();
        int ro=(WORD(sp)==2);
        sections[slot]=(Section){nfd,sz,0,ro,0,1};
        WORD(a[0])=0xc00+4*slot;
        a[0]=0; return 1;
    }

    if (!strcmp(n,"NtDuplicateObject") && a[0]==~0u && a[2]==~0u && data_get(a[1])) {
        if (!writable(a[3],4) || !readable(sp,12)) { a[0]=0xc0000005; return 1; }
        U flags=WORD(sp+8),from=(a[1]-DATA_HANDLE_BASE)/4,slot=0;
        if (flags&~7u) { a[0]=0xc000000d; return 1; }
        while (slot<DATA_MAX_HANDLES && data_slots[slot]) slot++;
        if (slot==DATA_MAX_HANDLES) { a[0]=0xc000009a; return 1; }
        data_slots[slot]=data_slots[from];
        if (flags&1) data_slots[from]=0;
        else data_refs[data_slots[slot]-1]++;
        WORD(a[3])=DATA_HANDLE_BASE+slot*4;
        a[0]=0; return 1;
    }
    /* Operations on an open DATA_HANDLE_BASE handle */
    DataHandle *h=data_get(a[0]);
    if (!h) return 0;

    if (!strcmp(n,"NtClose")) {
        U slot=(a[0]-DATA_HANDLE_BASE)/4;
        data_slots[slot]=0;
        if (--data_refs[h-data_handles]) { a[0]=0; return 1; }
        if (h->dirp) { closedir(h->dirp); h->dirp=NULL; }
        close(h->fd); h->fd=-1;
        if (h->del_on_close) {
            if (h->is_dir) rmdir(h->host_path);
            else unlink(h->host_path);
        }
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtFlushBuffersFile")) {
        if (!writable(a[1],8)) { a[0]=0xc0000005; return 1; }
        if (!h->is_dir) fsync(h->fd);
        WORD(a[1])=0; WORD(a[1]+4)=0; a[0]=0; return 1;
    }
    if (!strcmp(n,"NtReadFile") || !strcmp(n,"NtWriteFile")) {
        int writing=!strcmp(n,"NtWriteFile");
        if (!readable(sp,20)) { a[0]=0xc0000005; return 1; }
        U io=WORD(sp),buf=WORD(sp+4),len=WORD(sp+8),offp=WORD(sp+12);
        if (!writable(io,8)) { a[0]=0xc0000005; return 1; }
        U ev=a[1]&~1u;
        if (len && !data_check_buf(buf,len,writing)) { WORD(io)=a[0]=0xc0000005; WORD(io+4)=0; return 1; }
        uint64_t pos=h->pos;
        if (offp) {
            if (!readable(offp,8)) { WORD(io)=a[0]=0xc0000005; WORD(io+4)=0; return 1; }
            int64_t req; memcpy(&req,PTR(offp),8);
            if (req==-1) { struct stat st; pos=!fstat(h->fd,&st)?(uint64_t)st.st_size:h->pos; }
            else if (req!=-2) pos=(uint64_t)req;
        }
        ssize_t got=0;
        if (len) got=writing?pwrite(h->fd,PTR(buf),len,(off_t)pos):pread(h->fd,PTR(buf),len,(off_t)pos);
        if (got<0) { WORD(io)=a[0]=0xc0000001; WORD(io+4)=0; return 1; }
        if (!writing && len && got==0) {
            WORD(io)=a[0]=0xc0000011; WORD(io+4)=0;
            if (ev) sy_signal(ev);
            if (h->iocp_port>=0 && a[3] && !(a[1]&1u))
                post_to((U)h->iocp_port,(Packet){h->iocp_key,a[3],0xc0000011u,0});
            return 1;
        }
        h->pos=pos+(uint64_t)got;
        WORD(io)=0; WORD(io+4)=(U)got;
        if (ev) sy_signal(ev);
        if (h->iocp_port>=0 && a[3] && !(a[1]&1u) && !(h->skip_flags&1u))
            post_to((U)h->iocp_port,(Packet){h->iocp_key,a[3],0,(U)got});
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtReadFileScatter") || !strcmp(n,"NtWriteFileGather")) {
        int writing=!strcmp(n,"NtWriteFileGather");
        if (!readable(sp,20)) { a[0]=0xc0000005; return 1; }
        U io=WORD(sp),segs=WORD(sp+4),len=WORD(sp+8),offp=WORD(sp+12);
        if (!writable(io,8)) { a[0]=0xc0000005; return 1; }
        U ev=a[1]&~1u;
        uint64_t pos=h->pos;
        if (offp) {
            if (!readable(offp,8)) { WORD(io)=a[0]=0xc0000005; WORD(io+4)=0; return 1; }
            int64_t req; memcpy(&req,PTR(offp),8);
            if (req==-1) { struct stat st; pos=!fstat(h->fd,&st)?(uint64_t)st.st_size:h->pos; }
            else if (req!=-2) pos=(uint64_t)req;
        }
        U npages=(len+4095u)/4096u, total=0;
        if (npages && !readable(segs,npages*8u)) { WORD(io)=a[0]=0xc0000005; WORD(io+4)=0; return 1; }
        for (U i=0;i<npages;i++) {
            U seg=WORD(segs+i*8u);
            U chunk=(len-total<4096u)?(len-total):4096u;
            if (!data_check_buf(seg,chunk,writing)) { WORD(io)=a[0]=0xc0000005; WORD(io+4)=0; return 1; }
            ssize_t got=writing?pwrite(h->fd,PTR(seg),chunk,(off_t)(pos+total)):pread(h->fd,PTR(seg),chunk,(off_t)(pos+total));
            if (got<0) { WORD(io)=a[0]=0xc0000001; WORD(io+4)=0; return 1; }
            if (!writing && got==0) break;
            total+=(U)got;
            if ((U)got<chunk) break;
        }
        if (!writing && len && total==0) {
            WORD(io)=a[0]=0xc0000011; WORD(io+4)=0;
            if (ev) sy_signal(ev);
            if (h->iocp_port>=0 && a[3] && !(a[1]&1u))
                post_to((U)h->iocp_port,(Packet){h->iocp_key,a[3],0xc0000011u,0});
            return 1;
        }
        h->pos=pos+(uint64_t)total;
        WORD(io)=0; WORD(io+4)=total;
        if (ev) sy_signal(ev);
        if (h->iocp_port>=0 && a[3] && !(a[1]&1u) && !(h->skip_flags&1u))
            post_to((U)h->iocp_port,(Packet){h->iocp_key,a[3],0,total});
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtQueryInformationFile")) {
        U io=a[1],out=a[2];
        if (!readable(sp,4) || !writable(io,8)) { a[0]=0xc0000005; return 1; }
        U cls=WORD(sp);
        struct stat st;
        if (fstat(h->fd,&st)) { WORD(io)=a[0]=0xc0000001; WORD(io+4)=0; return 1; }
        WORD(io+4)=0;
        if (cls==4) { /* FileBasicInformation */
            if (a[3]<40) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,40)) { a[0]=0xc0000005; return 1; }
            data_fill_basic(&st,out);
            WORD(io)=0; WORD(io+4)=40; a[0]=0; return 1;
        }
        if (cls==5) { /* FileStandardInformation */
            if (a[3]<24) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,24)) { a[0]=0xc0000005; return 1; }
            data_fill_standard(&st,h->del_on_close,out);
            WORD(io)=0; WORD(io+4)=24; a[0]=0; return 1;
        }
        if (cls==6) { /* FileInternalInformation */
            if (a[3]<8) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,8)) { a[0]=0xc0000005; return 1; }
            uint64_t ino=(uint64_t)st.st_ino; memcpy(PTR(out),&ino,8);
            WORD(io)=0; WORD(io+4)=8; a[0]=0; return 1;
        }
        if (cls==9) { /* FileNameInformation */
            char gpath[540];
            snprintf(gpath,sizeof gpath,"\\Data%s%s",h->guest_rel[0]?"\\":"",h->guest_rel);
            U nch=(U)strlen(gpath),nbytes=2*nch;
            if (a[3]<4) { WORD(io)=a[0]=0xc0000004; return 1; }
            U copy=a[3]-4<nbytes?(a[3]-4)&~1u:nbytes;
            if (!writable(out,4+copy)) { a[0]=0xc0000005; return 1; }
            WORD(out)=nbytes;
            for (U k=0;k<copy/2;k++) { PTR(out+4)[2*k]=(B)gpath[k]; PTR(out+4)[2*k+1]=0; }
            WORD(io+4)=4+copy;
            WORD(io)=a[0]=(copy<nbytes)?0x80000005:0; return 1;
        }
        if (cls==14) { /* FilePositionInformation */
            if (a[3]<8) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,8)) { a[0]=0xc0000005; return 1; }
            memcpy(PTR(out),&h->pos,8);
            WORD(io)=0; WORD(io+4)=8; a[0]=0; return 1;
        }
        if (cls==16 || cls==17) { /* FileModeInformation / FileAlignmentInformation */
            if (a[3]<4) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,4)) { a[0]=0xc0000005; return 1; }
            WORD(out)=cls==16?(h->opts&0x3eu):0u;
            WORD(io)=0; WORD(io+4)=4; a[0]=0; return 1;
        }
        if (cls==18) { /* FileAllInformation */
            if (a[3]<104) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,104)) { a[0]=0xc0000005; return 1; }
            memset(PTR(out),0,104);
            data_fill_basic(&st,out);
            data_fill_standard(&st,h->del_on_close,out+40);
            uint64_t ino=(uint64_t)st.st_ino; memcpy(PTR(out+64),&ino,8);
            memcpy(PTR(out+80),&h->pos,8);
            WORD(out+88)=h->opts&0x3eu;
            WORD(io)=0; WORD(io+4)=104; a[0]=0; return 1;
        }
        if (cls==22) { /* FileStreamInformation */
            if (a[3]<24) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (h->is_dir) { WORD(io)=0; WORD(io+4)=0; a[0]=0; return 1; }
            const char *sname="::$DATA"; U nb=14;
            if (a[3]<24+nb) { WORD(io)=a[0]=0x80000005; return 1; }
            if (!writable(out,24+nb)) { a[0]=0xc0000005; return 1; }
            uint64_t sz=(uint64_t)st.st_size,al=(sz+4095)&~4095ULL;
            memset(PTR(out),0,24+nb);
            WORD(out+4)=nb; memcpy(PTR(out+8),&sz,8); memcpy(PTR(out+16),&al,8);
            for (U k=0;k<7;k++) PTR(out+24)[2*k]=(B)sname[k];
            WORD(io)=0; WORD(io+4)=24+nb; a[0]=0; return 1;
        }
        if (cls==34) { /* FileNetworkOpenInformation */
            if (a[3]<56) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,56)) { a[0]=0xc0000005; return 1; }
            uint64_t ct=data_unix_to_ft(st.st_ctime),at=data_unix_to_ft(st.st_atime),mt=data_unix_to_ft(st.st_mtime);
            uint64_t sz=h->is_dir?0:(uint64_t)st.st_size,al=(sz+4095)&~4095ULL;
            memset(PTR(out),0,56);
            memcpy(PTR(out),&ct,8); memcpy(PTR(out+8),&at,8);
            memcpy(PTR(out+16),&mt,8); memcpy(PTR(out+24),&mt,8);
            memcpy(PTR(out+32),&al,8); memcpy(PTR(out+40),&sz,8);
            WORD(out+48)=h->is_dir?0x10u:0x20u;
            WORD(io)=0; WORD(io+4)=56; a[0]=0; return 1;
        }
        if (cls==35) { /* FileAttributeTagInformation */
            if (a[3]<8) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,8)) { a[0]=0xc0000005; return 1; }
            WORD(out)=h->is_dir?0x10u:0x20u; WORD(out+4)=0;
            WORD(io)=0; WORD(io+4)=8; a[0]=0; return 1;
        }
        WORD(io)=a[0]=0xc0000003; return 1;
    }
    if (!strcmp(n,"NtSetInformationFile")) {
        U io=a[1],in=a[2];
        if (!readable(sp,4) || !writable(io,8)) { a[0]=0xc0000005; return 1; }
        U cls=WORD(sp);
        WORD(io+4)=0;
        if (cls==4) { WORD(io)=a[0]=0; return 1; } /* FileBasicInformation */
        if (cls==13) { /* FileDispositionInformation */
            if (a[3]<1 || !readable(in,1)) { a[0]=0xc0000005; return 1; }
            h->del_on_close=*PTR(in)?1:0;
            WORD(io)=a[0]=0; return 1;
        }
        if (cls==14) { /* FilePositionInformation */
            if (a[3]<8 || !readable(in,8)) { a[0]=0xc0000005; return 1; }
            memcpy(&h->pos,PTR(in),8);
            WORD(io)=a[0]=0; return 1;
        }
        if (cls==19 || cls==20) { /* FileAllocationInformation / FileEndOfFileInformation */
            if (a[3]<8 || !readable(in,8)) { a[0]=0xc0000005; return 1; }
            uint64_t sz; memcpy(&sz,PTR(in),8);
            if (!h->is_dir && ftruncate(h->fd,(off_t)sz)) { WORD(io)=a[0]=0xc000007f; return 1; }
            WORD(io)=a[0]=0; return 1;
        }
        if (cls==10) { /* FileRenameInformation */
            if (a[3]<12 || !readable(in,12)) { a[0]=0xc0000005; return 1; }
            U replace=*PTR(in)&1,root_h=WORD(in+4),nlen=WORD(in+8);
            if (12+nlen>a[3] || !readable(in+12,nlen)) { a[0]=0xc0000005; return 1; }
            char name[512],rel[512],dst[512];
            U nch=nlen/2; if (nch>=sizeof name) nch=sizeof name-1;
            for (U k=0;k<nch;k++) { U c=u16(PTR(in+12+2*k)); name[k]=c<128?(char)c:'?'; }
            name[nch]=0;
            if (!data_extract_rel(root_h,name,rel,sizeof rel)) {
                /* Relative to same parent directory */
                char parent[512]; snprintf(parent,sizeof parent,"%s",h->guest_rel);
                char *sl=strrchr(parent,'\\');
                if (sl) { *sl=0; snprintf(rel,sizeof rel,"%s\\%s",parent,name); }
                else snprintf(rel,sizeof rel,"%s",name);
            }
            if (data_resolve(rel,dst,sizeof dst,1)) { WORD(io)=a[0]=0xc000003a; return 1; }
            struct stat st;
            if (!replace && !stat(dst,&st)) { WORD(io)=a[0]=0xc0000035; return 1; }
            if (rename(h->host_path,dst)) { WORD(io)=a[0]=0xc0000022; return 1; }
            snprintf(h->host_path,sizeof h->host_path,"%s",dst);
            snprintf(h->guest_rel,sizeof h->guest_rel,"%s",rel);
            WORD(io)=a[0]=0; return 1;
        }
        if (cls==30 || cls==61) { /* FileCompletionInformation / FileReplaceCompletionInformation */
            if (a[3]<8 || !readable(in,8)) { a[0]=0xc0000005; return 1; }
            int pidx=port_index(WORD(in));
            if (pidx<0) { WORD(io)=a[0]=0xc0000008; return 1; }
            h->iocp_port=pidx; h->iocp_key=WORD(in+4);
            WORD(io)=a[0]=0; return 1;
        }
        if (cls==39) { /* FileValidDataLengthInformation */
            if (a[3]<8 || !readable(in,8)) { a[0]=0xc0000005; return 1; }
            WORD(io)=a[0]=0; return 1;
        }
        if (cls==41) { /* FileIoCompletionNotificationInformation */
            if (a[3]<4 || !readable(in,4)) { a[0]=0xc0000005; return 1; }
            h->skip_flags=WORD(in);
            WORD(io)=a[0]=0; return 1;
        }
        WORD(io)=a[0]=0xc0000003; return 1;
    }
    if (!strcmp(n,"NtQueryVolumeInformationFile")) {
        U io=a[1],out=a[2];
        if (!readable(sp,4) || !writable(io,8)) { a[0]=0xc0000005; return 1; }
        U cls=WORD(sp);
        WORD(io+4)=0;
        if (cls==1) { /* FileFsVolumeInformation */
            if (a[3]<18) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,18)) { a[0]=0xc0000005; return 1; }
            memset(PTR(out),0,18); WORD(out+8)=0x57503802u;
            WORD(io)=0; WORD(io+4)=18; a[0]=0; return 1;
        }
        if (cls==3 || cls==7) { /* FileFsSizeInformation / FileFsFullSizeInformation */
            U need=cls==3?24:32;
            if (a[3]<need) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,need)) { a[0]=0xc0000005; return 1; }
            struct statvfs v; memset(&v,0,sizeof v);
            fstatvfs(h->fd,&v);
            uint64_t total=v.f_blocks?(uint64_t)v.f_blocks*(v.f_frsize?v.f_frsize:4096)/4096ULL:(1ULL<<20);
            uint64_t avail=v.f_bavail?(uint64_t)v.f_bavail*(v.f_frsize?v.f_frsize:4096)/4096ULL:(1ULL<<19);
            memset(PTR(out),0,need);
            memcpy(PTR(out),&total,8);
            memcpy(PTR(out+8),&avail,8);
            if (cls==3) { WORD(out+16)=8; WORD(out+20)=512; }
            else { memcpy(PTR(out+16),&avail,8); WORD(out+24)=8; WORD(out+28)=512; }
            WORD(io)=0; WORD(io+4)=need; a[0]=0; return 1;
        }
        if (cls==4) { /* FileFsDeviceInformation */
            if (a[3]<8) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,8)) { a[0]=0xc0000005; return 1; }
            WORD(out)=7; WORD(out+4)=0x20;
            WORD(io)=0; WORD(io+4)=8; a[0]=0; return 1;
        }
        if (cls==5) { /* FileFsAttributeInformation */
            if (a[3]<20) { WORD(io)=a[0]=0xc0000004; return 1; }
            if (!writable(out,20)) { a[0]=0xc0000005; return 1; }
            memset(PTR(out),0,20);
            WORD(out)=0x003e70ffu; WORD(out+4)=255; WORD(out+8)=8;
            const char *fs="NTFS";
            for (U k=0;k<4;k++) PTR(out+12)[2*k]=(B)fs[k];
            WORD(io)=0; WORD(io+4)=20; a[0]=0; return 1;
        }
        WORD(io)=a[0]=0xc0000003; return 1;
    }
    if (!strcmp(n,"NtQueryDirectoryFile")) {
        if (!readable(sp,28)) { a[0]=0xc0000005; return 1; }
        U io=WORD(sp),out=WORD(sp+4),outlen=WORD(sp+8),cls=WORD(sp+12),patp=WORD(sp+20),restart=WORD(sp+24);
        if (!writable(io,8)) { a[0]=0xc0000005; return 1; }
        U hdr=cls==1?64:cls==2?68:cls==3?94:cls==37?104:0;
        if (!hdr) { WORD(io+4)=0; WORD(io)=a[0]=0xc0000003; return 1; }
        int first=!h->dir_started || restart;
        if (restart && h->dirp) { rewinddir(h->dirp); h->dir_started=0; }
        if (!h->dirp) {
            h->dirp=opendir(h->host_path);
            if (!h->dirp) { WORD(io+4)=0; WORD(io)=a[0]=0x80000006; return 1; }
        }
        if (first) {
            h->dir_pat[0]=0;
            if (patp && !guest_name(patp,h->dir_pat)) { WORD(io+4)=0; WORD(io)=a[0]=0xc0000005; return 1; }
            h->dir_started=1;
        }
        struct dirent *e;
        while ((e=readdir(h->dirp))) {
            if (!strcmp(e->d_name,".") || !strcmp(e->d_name,"..")) continue;
            if (!dir_match(h->dir_pat,e->d_name)) continue;
            U nch=(U)strlen(e->d_name),nbytes=2*nch;
            if (hdr+nbytes>outlen || !writable(out,hdr+nbytes)) {
                WORD(io+4)=0; WORD(io)=a[0]=0x80000005; return 1;
            }
            char child[512]; struct stat st; memset(&st,0,sizeof st);
            if (snprintf(child,sizeof child,"%s/%s",h->host_path,e->d_name)<(int)sizeof child) stat(child,&st);
            uint64_t ct=data_unix_to_ft(st.st_ctime),at=data_unix_to_ft(st.st_atime),mt=data_unix_to_ft(st.st_mtime);
            uint64_t sz=S_ISDIR(st.st_mode)?0:(uint64_t)st.st_size,al=(sz+4095)&~4095ULL;
            memset(PTR(out),0,hdr);
            WORD(out+4)=(U)st.st_ino;
            memcpy(PTR(out+8),&ct,8); memcpy(PTR(out+16),&at,8);
            memcpy(PTR(out+24),&mt,8); memcpy(PTR(out+32),&mt,8);
            memcpy(PTR(out+40),&sz,8); memcpy(PTR(out+48),&al,8);
            WORD(out+56)=S_ISDIR(st.st_mode)?0x10u:0x20u;
            WORD(out+60)=nbytes;
            for (U k=0;k<nch;k++) { PTR(out+hdr)[2*k]=(B)e->d_name[k]; PTR(out+hdr)[2*k+1]=0; }
            WORD(io+4)=hdr+nbytes; WORD(io)=a[0]=0; return 1;
        }
        WORD(io+4)=0;
        WORD(io)=a[0]=(first && h->dir_pat[0] && strcmp(h->dir_pat,"*") && strcmp(h->dir_pat,"*.*"))?0xc000000f:0x80000006;
        return 1;
    }
    if (!strcmp(n,"NtQueryObject")) {
        U cls=a[1],out=a[2],len=a[3],ret=readable(sp,4)?WORD(sp):0;
        if (cls==1) { /* ObjectNameInformation */
            char full[560];
            snprintf(full,sizeof full,"\\Device\\HarddiskVolume1\\Data%s%s",h->guest_rel[0]?"\\":"",h->guest_rel);
            U nch=(U)strlen(full),nb=2*nch,need=8+nb+2;
            if (ret && writable(ret,4)) WORD(ret)=need;
            if (len<need) { a[0]=0xc0000023; return 1; }
            if (!writable(out,need)) { a[0]=0xc0000005; return 1; }
            *(uint16_t *)PTR(out)=(uint16_t)nb;
            *(uint16_t *)PTR(out+2)=(uint16_t)(nb+2);
            WORD(out+4)=out+8;
            for (U k=0;k<nch;k++) { PTR(out+8)[2*k]=(B)full[k]; PTR(out+8)[2*k+1]=0; }
            PTR(out+8+nb)[0]=PTR(out+8+nb)[1]=0;
            a[0]=0; return 1;
        }
        if (cls==4) { /* ObjectHandleFlagInformation */
            if (len<2 || !writable(out,2)) { a[0]=0xc0000005; return 1; }
            PTR(out)[0]=PTR(out)[1]=0;
            if (ret && writable(ret,4)) WORD(ret)=2;
            a[0]=0; return 1;
        }
        return 0;
    }
    if (!strcmp(n,"NtQuerySecurityObject")) {
        static const U sd[]={0x80040001,20,32,0,48,
                0x101,0x05000000,18,0x201,0x05000000,32,544,
                0x001c0002,1,0x00140000,0x1f01ff,0x101,0x05000000,18};
        U ret=readable(sp,4)?WORD(sp):0;
        if (!ret || !writable(ret,4)) { a[0]=0xc0000005; return 1; }
        WORD(ret)=sizeof sd;
        if (a[3]<sizeof sd) { a[0]=0xc0000023; return 1; }
        if (!writable(a[2],sizeof sd)) { a[0]=0xc0000005; return 1; }
        memcpy(PTR(a[2]),sd,sizeof sd);
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtSetInformationObject")) {
        if (a[1]==4) { a[0]=0; return 1; }
        return 0;
    }
    if (!strcmp(n,"NtSetSecurityObject")) { a[0]=0; return 1; }
    if (!strcmp(n,"NtFsControlFile") || !strcmp(n,"NtDeviceIoControlFile")) {
        if (!readable(sp,8)) { a[0]=0xc0000005; return 1; }
        U io=WORD(sp),code=WORD(sp+4);
        if (!writable(io,8)) { a[0]=0xc0000005; return 1; }
        WORD(io+4)=0;
        if (code==0x900c4u) { WORD(io)=a[0]=0; return 1; } /* FSCTL_SET_SPARSE */
        WORD(io)=a[0]=0xc0000010; return 1; /* STATUS_INVALID_DEVICE_REQUEST */
    }
    return 0;
}

static int data_image_fd(U file,const char **name) {
    DataHandle *h=data_get(file);
    if (!h || h->is_dir) return -1;
    *name=h->guest_rel;
    return h->fd;
}
