/* Read-only REGF subset. All cell references are relative to the first
 * hbin. Keep each handle paired with its hive, even for relative opens. */
typedef struct { B *data; U size; } Hive;
typedef struct { Hive *h; B *nk; } Key;
static const char *const hive_names[5]={"SYSTEM","SOFTWARE","SECURITY","SAM","DEFAULT"};
static Hive hives[5];
static Key keys[128];
static char control_set[24];

static B *cell(Hive *h,U off,U need) {
    check(off<=h->size-4 && !(off&7),"registry offset");
    B *p=h->data+off;
    U len=0-u32(p);
    check(len>=4 && len<=h->size-off && need<=len-4,"registry cell");
    return p+4;
}
static int matches(B *p,U len,int compact,const char *s) {
    if (!compact) return !(len&1) && equal_name(p,len/2,s);
    return len==strlen(s) && !strncasecmp((char *)p,s,len);
}
static B *subindex(Hive *h,U off,const char *name,U depth,U *index) {
    check(depth<4,"registry index depth");
    B *p=cell(h,off,4);
    U n=u16(p+2),stride=4;
    if (!memcmp(p,"lf",2) || !memcmp(p,"lh",2)) stride=8;
    else check(!memcmp(p,"li",2) || !memcmp(p,"ri",2),"registry index format");
    cell(h,off,4+n*stride);
    for (U i=0;i<n;i++) {
        U child=u32(p+4+i*stride);
        if (*p=='r') {
            B *found=subindex(h,child,name,depth+1,index);
            if (found) return found;
        } else {
            B *nk=cell(h,child,76);
            check(!memcmp(nk,"nk",2),"key signature");
            U len=u16(nk+72);
            cell(h,child,76+len);
            if (index ? (*index)--==0 : matches(nk+76,len,nk[2]&32,name)) return nk;
        }
    }
    return NULL;
}
static Key root_key(Hive *h) {
    return (Key){h,cell(h,u32(h->data-4096+36),76)};
}
// HKU is a mount point. Only the firmware DEFAULT hive is mounted.
static B user_key[76]={ 'n','k',32 };
static B default_mount[84]={ 'n','k',32,[72]=8,[76]='.','D','E','F','A','U','L','T' };
static B boot_key[76],processor_key[76],machine_key[76];
typedef struct { char name[512],target[512]; U root,refs,session_id,session_bound; } Directory;
// Shared using hive-relative offsets, never process-local host pointers.
// Parent waits while BootPrep runs. Concurrent writers need a lock later.
typedef struct { U key,original,present,type,len; char name[512]; B data[65536]; } Change;
#define NCHANGES 16384
#define NVKEYS 8192
// A created key is a synthetic "nk" cell with no hive subkeys or values, so readers need no special case.
typedef struct { U parent,live; B nk[76+256]; } VKey;
#define NPROFILES 4096
#define NPROFILE_DATA 64
#define DIR_HANDLE_BASE 0x20000u
typedef struct { char path[512]; U open,size,position,data_slot; B info[40]; } Profile;
#define SY_OBJECTS 24576
typedef struct { U type,refs,owner,max; int count; char name[96]; } SyObject;
#define MOBILEUI_PID 252u
#define SERVICE_CAPACITY 23 /* 0x7f00+PID stays below 0x8000 */
#define APP_PID_BASE MOBILEUI_PID
#include "app_handles.h"
typedef struct {
#define TOKEN_GROUPS 512
    struct ServiceToken {
        U owner,access,type,auth[2],sid_len;
        B sid[68];
        U ngroups,npriv,package_len; B package[68];
        struct { U size,attrs; B sid[68]; } groups[TOKEN_GROUPS],restricted[32];
        U nrestricted,filter;
        U priv[64][3];
    } tokens[256],primary[SERVICE_CAPACITY];
    struct { U pid,parent,slot,thread_owner,started,priority,exit_status; char cmd[512],image[160]; struct ServiceToken primary; } apps[APP_MAX];
    U app_count,app_exit[APP_MAX];
    U service_exit[SERVICE_CAPACITY],console[SERVICE_CAPACITY],ril_pid;
    struct GuestState { uint64_t name; U stamp,len,limit; B data[4096]; } states[1024];
    U launch_ui,ui_owner;
    U shell_rpc_count;
    struct ShellRpc { char path[512],target[512]; } shell_rpc[16];
    char data_root[256];
    U state_serial,scm_registry_ready,boot_events,failed_children;
    U persistent,reg_lock;
    _Alignas(4096) U created,count,files;
    Profile profiles[NPROFILES];
    U nprofile_data;
    B profile_data[NPROFILE_DATA][1048576];
    Change values[NCHANGES];
    U nvkeys,ndead; VKey vkeys[NVKEYS]; U dead[256];
    _Alignas(4096) Directory csr_dirs[96];
    U luid_count,csr_count,sync_count,rpc_host;
    struct GuestUuid { B node[6]; U sequence,initialized; uint64_t next; } uuids;
    B boot_id[16];
    uint64_t boot_time,wininit_time,boot_mono_ns;
    char wininit_cmd[512];
    U child_pid[4],svc_child_pid[SERVICE_CAPACITY],wininit_foreground,wininit_exception_port,wininit_created,wininit_handles,wininit_critical,error_port,error_owner,env_size; B env[65536];
    struct { U kind,owner,signaled; } events[32];
    struct { char name[96]; U size; } composition[64];
    _Alignas(4096) B composition_data[64][65536];
    U next_texture;
    struct SharedTexture {
        U live,bytes,rt_size,priv_size,client,submitted;
        B rt[4096],priv[1024],allocation[32];
    } textures[16];
    _Alignas(4096) B texture_data[16][4194304];
    /* Last fence-complete scanout per client for software flip chains. */
    struct ClientFrame { U pid,seq; U pixels[768*1280]; } client_frames[4];
    U fence_serial,shared_fences[64];
    U sy_lock; SyObject sy[SY_OBJECTS];
    struct GuestReplyPool {
        U sizes[4];
        _Alignas(4096) B data[4][65536];
    } replies[SERVICE_CAPACITY+1];
} Session;
static Session *session;
static int session_fd;
#define boot_key_created (session->created)
#define changes (session->values)
#define nchanges (session->count)
#define directories (session->profiles)
#define ndirs (session->files)
static void share_state(int child_mode) {
    session_fd=child_mode?99:memfd_create("wp8-state",0);
    check(session_fd>=0 && (child_mode || !ftruncate(session_fd,sizeof(Session))),"session storage");
    session=mmap(NULL,sizeof(Session),PROT_READ|PROT_WRITE,MAP_SHARED,session_fd,0);
    check(session!=MAP_FAILED,"session mapping");
}
static U key_id(Key k) {
    B *first=(B *)session->vkeys;
    if (k.nk>=first && k.nk<first+sizeof session->vkeys) return 0xe0000000u|(U)((k.nk-first)/sizeof(VKey));
    if (k.nk==user_key) return 0xdffffffeu;
    return k.nk==machine_key?~2u:k.nk==boot_key?~0u:k.nk==processor_key?~1u:(U)(k.nk-k.h->data) | ((U)(k.h-hives)<<28);
}
static int key_dead(U id) {
    for (U i=0;i<session->ndead;i++) if (session->dead[i]==id) return 1;
    return 0;
}
static VKey *vchild(U parent,const char *name,U *index) {
    for (U i=0;i<session->nvkeys;i++) {
        VKey *v=session->vkeys+i;
        if (!v->live || v->parent!=parent) continue;
        if (index ? (*index)--==0 : matches(v->nk+76,u16(v->nk+72),1,name)) return v;
    }
    return NULL;
}
static Key child_key(Key k,const char *name) {
    if (boot_key_created && k.nk && k.h==hives && !strcasecmp(name,"BootPrep") &&
        matches(k.nk+76,u16(k.nk+72),k.nk[2]&32,"Control")) return (Key){k.h,boot_key};
    if (!k.nk) return k;
    VKey *v=vchild(key_id(k),name,NULL);
    if (v) return (Key){k.h,v->nk};
    if (u32(k.nk+20)) k.nk=subindex(k.h,u32(k.nk+28),name,0,NULL);
    else k.nk=NULL;
    if (k.nk && key_dead(key_id(k))) k.nk=NULL;
    return k;
}
/* The index-th subkey: surviving hive keys first, then created ones. */
static B *nth_child(Key k,U index) {
    if (k.nk==user_key) return index?NULL:default_mount;
    U n=u32(k.nk+20);
    for (U i=0;i<n;i++) {
        U j=i;
        B *nk=subindex(k.h,u32(k.nk+28),NULL,0,&j);
        if (!nk || key_dead(key_id((Key){k.h,nk}))) continue;
        if (!index--) return nk;
    }
    VKey *v=vchild(key_id(k),NULL,&index);
    return v?v->nk:NULL;
}
static B *value(Key k,const char *name,U index) {
    if (!k.nk) return NULL;
    U count=u32(k.nk+36);
    if (!count || index>=count) return NULL;
    check(count<65536,"registry value count");
    B *list=cell(k.h,u32(k.nk+40),4*count);
    for (U i=index;i<count;i++) {
        U off=u32(list+i*4);
        B *v=cell(k.h,off,20);
        check(!memcmp(v,"vk",2),"value signature");
        U len=u16(v+2);
        cell(k.h,off,20+len);
        if (!name || matches(v+20,len,v[16]&1,name)) return v;
    }
    return NULL;
}
static B *value_data(Key k,B *v,U len) {
    if (v[7]&128) { check(len<=4,"inline value"); return v+8; }
    return len?cell(k.h,u32(v+8),len):v;
}
static void mount_registry(void) {
    for (U i=0;i<5;i++) {
        const char *name=hive_names[i];
        U len;
        B *b=stream(mft+1024*find_record(find_record(system32,"config"),name),&len);
        check(len>=8192 && !memcmp(b,"regf",4) && u32(b+4)==u32(b+8) &&
              u32(b+40)>=4096 && u32(b+40)<=len-4096,"registry header");
        hives[i]=(Hive){b+4096,u32(b+40)};
    }
    Key select=child_key(root_key(hives),"Select");
    B *v=value(select,"Current",0);
    if (!v) v=value(select,"Default",0);
    check(v && (u32(v+4)&0x7fffffff)==4,"control set selector");
    snprintf(control_set,sizeof control_set,"ControlSet%03u",u32(value_data(select,v,4)));
    fprintf(stderr,"mounted SYSTEM (%s), SOFTWARE, SECURITY, SAM and DEFAULT read-only\n",control_set);
}
static int readable(U p,U size) {
    return vm_access(p,size,6) || (size<=csr_size && p-csr_base<=csr_size-size) || writable(p,size) || view_access(p,size,0) || (size<=nt.size && p-(U)(uintptr_t)nt.base<=nt.size-size) ||
        (size<=sm.size && p-(U)(uintptr_t)sm.base<=sm.size-size) || (size<=4096 && p-SHARED<=4096-size);
}
static int guest_name(U us,char *out) {
    if (!readable(us,8)) return 0;
    U len=u16(PTR(us)),p=WORD(us+4);
    if (len>1022 || (len&1) || (len && !readable(p,len))) return 0;
    for (U j=0;j<len;j+=2) {
        U c=u16(PTR(p+j));
        if (!c || c>127) return 0;
        out[j/2]=c;
    }
    out[len/2]=0;
    return 1;
}
static Key *key_handle(U handle) {
    U i=(handle-0x1000)/4;
    return !(handle&3) && i<128 && keys[i].nk?keys+i:NULL;
}
/* Walks path (modified in place) from root handle, or from \Registry\Machine. */
static Change *changed(Key k,const char *name,B *v);
static U resolve_key(char *path,U root,Key *result) {
    Key k={0};
    if (!strcasecmp(path,"\\Registry\\Machine\\Hardware\\Description\\System\\CentralProcessor\\0")) {
        k=(Key){hives,processor_key};
        goto found;
    }
    char *save=NULL,*part=strtok_r(path,"\\",&save);
    if (root) {
        Key *base=key_handle(root);
        if (!base) return 0xc0000008;
        k=*base;
    } else {
        if (!part || strcasecmp(part,"Registry")) return 0xc0000034;
        part=strtok_r(NULL,"\\",&save);
        if (!part) return 0xc0000034;
        if (!strcasecmp(part,"Machine")) k=(Key){hives,machine_key};
        else if (!strcasecmp(part,"User")) k=(Key){hives+4,user_key};
        else return 0xc0000034;
        part=strtok_r(NULL,"\\",&save);
    }
    if (k.nk==user_key) {
        if (!part) goto found;
        if (strcasecmp(part,".DEFAULT") && strcasecmp(part,"S-1-5-18") &&
            !(session->launch_ui && (!strcasecmp(part,"S-1-5-19") || !strcasecmp(part,"S-1-5-20") ||
              (!strncasecmp(part,"S-1-5-21-",9) && (strlen(part)<=8 || strcasecmp(part+strlen(part)-8,"_Classes"))))))
            return 0xc0000034;
        k=root_key(hives+4);
        part=strtok_r(NULL,"\\",&save);
    }
    if (k.nk==machine_key) {
        if (!part) goto found;
        int hv=-1;
        for (int q=0;q<5;q++) if (!strcasecmp(part,hive_names[q])) hv=q;
        if (hv<0) return 0xc0000034;
        k=root_key(hives+hv);
        part=strtok_r(NULL,"\\",&save);
    }
    for (;part;part=strtok_r(NULL,"\\",&save)) {
        if (k.h==hives && k.nk==root_key(hives).nk && !strcasecmp(part,"CurrentControlSet")) part=control_set;
        Key next=child_key(k,part);
        if (!next.nk && k.h==hives+3 && k.nk==root_key(hives+3).nk && !strcasecmp(part,"SAM")) {
            next=child_key(root_key(hives+2),"SAM");
            if (next.nk) {
                Key inner=child_key(next,"SAM");
                if (inner.nk) next=inner;
            } else next=k;
        }
        k=next;
        if (!k.nk) return 0xc0000034;
    }
found:
    *result=k;
    return 0;
}
#include "key_dacl.h"
static U key_rights[128];
static U query_key_dacl(Key *k,U buf,U size,U sp) {
    if (!(key_rights[k-keys]&0x20000)) return 0xc0000022;
    if (!readable(sp,4) || !writable(WORD(sp),4)) return 0xc0000005;
    if (!k->h || (key_id(*k)>>28)>=5) return 0xc00000bb;
    const B *acl;
    U len,control;
    U status=persisted_dacl(k->h->data,k->h->size,u32(k->nk+44),&acl,&len,&control);
    if (status) return status;
    WORD(WORD(sp))=20+len;
    if (size<20+len) return 0xc0000023;
    if (!writable(buf,20+len)) return 0xc0000005;
    U sd[]={1|(control<<16),0,0,0,len?20:0};
    memcpy(PTR(buf),sd,20);
    if (len) memcpy(PTR(buf+20),acl,len);
    fprintf(stderr,"P%u returned registry DACL size=%u\n",WORD(TEB+32),len);
    return 0;
}
static U assign_key(U out,Key k,U access) {
    for (U i=0;i<128;i++) if (!keys[i].nk) {
        keys[i]=k; key_rights[i]=access; WORD(out)=0x1000+4*i;
        fprintf(stderr,"opened key %x values=%u\n",WORD(out),u32(k.nk+36));
        return 0;
    }
    return 0xc000009a;
}
static U open_key(U out,U oa,U access) {
    char path[512];
    check(writable(out,4) && readable(oa,24),"open key arguments");
    if (!guest_name(WORD(oa+8),path)) return 0xc0000034;
    Key k;
    U status=resolve_key(path,WORD(oa+4),&k);
    return status?status:assign_key(out,k,access);
}
static uint64_t system_time(void);
static void reg_lock(void) { while (__atomic_exchange_n(&session->reg_lock,1,__ATOMIC_ACQUIRE)) usleep(50); }
static void reg_unlock(void) { __atomic_store_n(&session->reg_lock,0,__ATOMIC_RELEASE); }
/* NtCreateKey: open, else create the last path component under an existing parent. */
static U create_key(U out,U oa,U disposition,U access) {
    char path[512],copy[512];
    check(writable(out,4) && readable(oa,24),"create key arguments");
    if (!guest_name(WORD(oa+8),path)) return 0xc0000034;
    U root=WORD(oa+4),made=0;
    Key k,parent;
    strcpy(copy,path);
    reg_lock();
    U status=resolve_key(copy,root,&k);
    if (status==0xc0000034) {
        size_t n=strlen(path);
        while (n && path[n-1]=='\\') path[--n]=0;
        char *slash=strrchr(path,'\\'),*leaf=slash?slash+1:path;
        if (slash) *slash=0;
        status=resolve_key(slash?path:(char[]){0},root,&parent);
        size_t len=strlen(leaf);
        if (!status && (parent.nk==machine_key || parent.nk==user_key || !len || len>255)) status=0xc0000022;
        if (!status) {
            U i=0;
            while (i<session->nvkeys && session->vkeys[i].live) i++;
            check(i<NVKEYS,"created key capacity");
            if (i==session->nvkeys) session->nvkeys++;
            VKey *v=session->vkeys+i;
            // A reused slot must not inherit the values of the deleted key.
            for (U c=0;c<nchanges;c++) if (changes[c].key==(0xe0000000u|i)) changes[c].key=~3u;
            memset(v,0,sizeof *v);
            memcpy(v->nk,"nk",2); v->nk[2]=32; v->nk[72]=len; v->nk[73]=len>>8;
            memcpy(v->nk+76,leaf,len);
            uint64_t now=system_time(); memcpy(v->nk+4,&now,8);
            v->parent=key_id(parent); v->live=1;
            k=(Key){parent.h,v->nk}; made=1;
        }
    }
    reg_unlock();
    if (!status) status=assign_key(out,k,access);
    if (!status && disposition) { check(writable(disposition,4),"disposition"); WORD(disposition)=made?1:2; }
    return status;
}
static U delete_key(Key k) {
    if (k.nk==machine_key || k.nk==user_key || k.nk==root_key(k.h).nk || k.nk==boot_key || k.nk==processor_key) return 0xc0000022;
    U id=key_id(k);
    if (nth_child(k,0)) return 0xc0000121; // STATUS_CANNOT_DELETE: has subkeys
    reg_lock();
    if ((id>>28)==14) session->vkeys[id&0xfffffff].live=0;
    else if (!key_dead(id)) { check(session->ndead<256,"deleted key capacity"); session->dead[session->ndead++]=id; }
    reg_unlock();
    return 0;
}
/* Value count and the longest name/data, including the overlay. */
static U value_stats(Key k,U *maxname,U *maxdata) {
    U count=0,id=key_id(k);
    B *v;
    *maxname=*maxdata=0;
    for (U j=0;(v=value(k,NULL,j));j++) {
        if (changed(k,NULL,v)) continue;
        U n=u16(v+2)*((v[16]&1)?2:1),d=u32(v+4)&0x7fffffff;
        count++; if (n>*maxname) *maxname=n; if (d>*maxdata) *maxdata=d;
    }
    for (U i=0;i<nchanges;i++) {
        Change *c=changes+i;
        if (c->key!=id || !c->present) continue;
        U n=2*strlen(c->name);
        count++; if (n>*maxname) *maxname=n; if (c->len>*maxdata) *maxdata=c->len;
    }
    return count;
}
// Volatile writes never touch the FFU or the imported disk.
static Change *changed(Key k,const char *name,B *v) {
    for (U i=0;i<nchanges;i++) {
        Change *c=changes+i;
        if (c->key==key_id(k) && (name?!strcasecmp(c->name,name):v && (U)(v-k.h->data)==c->original)) return c;
    }
    return NULL;
}
static U change_value(Key k,U *a,int remove) {
    char name[512];
    if (!guest_name(a[1],name)) return 0xc000000d;
    Change *c=changed(k,name,NULL);
    B *v=value(k,name,0);
    if (remove && !(c?c->present:v!=NULL)) return 0xc0000034;
    if (!c) {
        check(nchanges<NCHANGES,"registry overlay capacity");
        c=changes+nchanges++;
        c->key=key_id(k); c->original=v?(U)(v-k.h->data):0;
        strcpy(c->name,name);
    }
    c->present=!remove;
    if (!remove) {
        check(writable(a[13],8),"set value stack");
        U p=WORD(a[13]),len=WORD(a[13]+4);
        check(len<=65536 && (!len || readable(p,len)),"set value data");

        if (len) memcpy(c->data,PTR(p),len);
        c->type=a[3]; c->len=len;
    }
    return 0;
}
static void seed_processor(void) {
    for (U j=0;j<nchanges;j++) if (changes[j].key==~1u) return;
    const char *id="ARMv7 (Thumb-2)";
    Change *c=changes+nchanges++;
    c->key=~1u; c->present=1; c->type=1;
    strcpy(c->name,"Identifier");
    c->len=2*(strlen(id)+1);
    for (U j=0;id[j];j++) c->data[2*j]=id[j];
}
static U query_many(Key k,U *a) {
    U entries=a[1],count=a[2],out=a[3],sp=a[13];
    if (!count || count>256) return 0xc000000d;
    if (!readable(sp,8) || !writable(entries,16*count)) return 0xc0000005;
    U length=WORD(sp),required=WORD(sp+4);
    if (!writable(length,4) || (required && !writable(required,4))) return 0xc0000005;
    U cap=WORD(length),total=0,status=0;
    struct { const B *data; U size,type,offset; } items[256];
    reg_lock();
    for (U i=0;i<count;i++) {
        char name[512];
        if (!guest_name(WORD(entries+16*i),name)) { status=0xc0000005; break; }
        B *v=value(k,name,0);
        Change *c=changed(k,name,NULL);
        if (!(c?c->present:v!=NULL)) { status=0xc0000034; break; }
        U size=c?c->len:u32(v+4)&0x7fffffff;
        if (size>65536) { status=0xc00000bb; break; }
        total=(total+3)&~3u;
        items[i]=(typeof(items[0])){c?c->data:value_data(k,v,size),size,c?c->type:u32(v+12),total};
        total+=size;
    }
    if (!status) {
        if (required) WORD(required)=total;
        if (cap<total) status=0x80000005;
        else if (total && !writable(out,total)) status=0xc0000005;
        else {
            if (total) memset(PTR(out),0,total);
            for (U i=0;i<count;i++) {
                U e=entries+16*i;
                WORD(e+4)=items[i].size; WORD(e+8)=items[i].offset; WORD(e+12)=items[i].type;
                if (items[i].size) memcpy(PTR(out+items[i].offset),items[i].data,items[i].size);
            }
            WORD(length)=total;
        }
    }
    reg_unlock();
    fprintf(stderr,"P%u registry batch count=%u bytes=%u status=%08x\n",WORD(TEB+32),count,total,status);
    return status;
}
static U query_value(Key k,U *a,int enumerate) {
    char name[512];
    check(writable(a[13],8),"registry stack");
    U len=WORD(a[13]),ret=WORD(a[13]+4);
    check(writable(ret,4),"registry length");
    if (!enumerate && !guest_name(a[1],name)) return 0xc0000034;
    if (k.nk==processor_key && !enumerate) fprintf(stderr,"processor value %s\n",name);
    B *v=NULL;
    Change *c=NULL;
    if (!enumerate) {
        v=value(k,name,0);
        c=changed(k,name,NULL);
    } else {
        U index=a[1];
        for (U j=0;(v=value(k,NULL,j));j++) {
            c=changed(k,NULL,v);
            if (c && !c->present) continue;
            if (!index--) break;
        }
        if (!v) {
            c=NULL;
            for (U i=0;i<nchanges;i++) {
                Change *x=changes+i;
                if (x->key==key_id(k) && !x->original && x->present && !index--) { c=x; break; }
            }
        }
    }
    if (!(c?c->present:v!=NULL)) return enumerate?0x8000001a:0xc0000034;
    U n=c?strlen(c->name):u16(v+2),compact=c?1:v[16]&1,bytes=compact?2*n:n;
    U size=c?c->len:u32(v+4)&0x7fffffff,kind=c?c->type:u32(v+12);
    check(size<=65536 && a[2]<=2,"registry information class");
    U header=a[2]==1?20:12;
    U data=a[2]==2?12:(header+bytes+3)&~3u;
    U need=a[2]?data+size:header+bytes;
    WORD(ret)=need;
    if (len<header) return 0xc0000023;
    U p=a[3];
    if (len<need) { // the fixed fields are still returned: callers size their retry from them
        check(writable(p,header),"value header");
        memset(PTR(p),0,header);
        WORD(p+4)=kind;
        if (a[2]!=2) WORD(p+header-4)=bytes;
        if (a[2]) WORD(p+8)=size;
        return 0x80000005;
    }
    check(writable(p,need),"value buffer");
    memset(PTR(p),0,need);
    WORD(p+4)=kind;
    if (a[2]!=2) {
        WORD(p+header-4)=bytes;
        if (compact) for (U i=0;i<n;i++) PTR(p+header)[i*2]=c?c->name[i]:v[20+i];
        else memcpy(PTR(p+header),v+20,n);
    }
    if (a[2]) {
        if (a[2]==1) WORD(p+8)=data;
        WORD(p+(a[2]==1?12:8))=size;
        memcpy(PTR(p+data),c?c->data:value_data(k,v,size),size);
    }
    return 0;
}

static U enumerate_key(Key k,U *a) {
    U index=a[1],out=a[3];
    B *nk=nth_child(k,index);
    if (!nk) return 0x8000001a;
    check(readable(a[13],8),"enumerate key");
    U cap=WORD(a[13]),result=WORD(a[13]+4),compact=nk[2]&32;
    U bytes=u16(nk+72)*(compact?2:1);
    check(writable(result,4),"key length");
    WORD(result)=16+bytes;
    if (cap<16) return 0xc0000023;
    U n=cap-16<bytes?cap-16:bytes;
    check(writable(out,16+n),"key basic information");
    memcpy(PTR(out),nk+4,8);
    WORD(out+8)=0; WORD(out+12)=bytes;
    if (compact) {
        for (U i=0;i<n;i++) PTR(out+16)[i]=(i&1)?0:nk[76+i/2];
    } else memcpy(PTR(out+16),nk+76,n);
    return n==bytes?0:0x80000005;
}

// Construct KeyNameInformation from the resolved handle rather than its
// last path component. Persisted names can be compressed or UTF-16.
static U query_key_name(Key k,U out,U len,U ret) {
    B *parts[128];
    U depth=0,bytes=0;
    char prefix[128];
    while (k.nk!=machine_key && k.nk!=user_key && k.nk!=processor_key && k.nk!=root_key(k.h).nk) {
        if (depth>=128 || k.nk==boot_key || memcmp(k.nk,"nk",2)) return 0xc000000d;
        B *node=k.nk;
        U id=key_id(k),size=u16(node+72);
        if (!(node[2]&32) && (size&1)) return 0xc000000d;
        if ((id>>28)==14) {
            if (size>256 || (id&0xfffffff)>=session->nvkeys) return 0xc000000d;
            U parent=session->vkeys[id&0xfffffff].parent;
            if ((parent>>28)==14 && (parent&0xfffffff)<session->nvkeys)
                k.nk=session->vkeys[parent&0xfffffff].nk;
            else if ((parent>>28)==(U)(k.h-hives) && (parent&0xfffffff)>=4)
                k.nk=cell(k.h,(parent&0xfffffff)-4,76);
            else return 0xc000000d;
        } else {
            cell(k.h,(id&0xfffffff)-4,76+size);
            k.nk=cell(k.h,u32(node+16),76);
        }
        bytes+=2+size*((node[2]&32)?2:1);
        parts[depth++]=node;
    }
    if (k.nk==processor_key) strcpy(prefix,"\\REGISTRY\\MACHINE\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0");
    else if (k.nk==user_key) strcpy(prefix,"\\REGISTRY\\USER");
    else if (k.h==hives+4) strcpy(prefix,"\\REGISTRY\\USER\\.DEFAULT");
    else if (k.nk==machine_key) strcpy(prefix,"\\REGISTRY\\MACHINE");
    else snprintf(prefix,sizeof prefix,"\\REGISTRY\\MACHINE\\%s",hive_names[k.h-hives]);
    bytes+=2*strlen(prefix);
    if (ret) WORD(ret)=bytes+4;
    if (len<4) return 0xc0000023;
    if (len>bytes+4) len=bytes+4;
    if (!writable(out,len)) return 0xc0000005;
    WORD(out)=bytes;
    U pos=4;
    for (U i=0;prefix[i] && pos+2<=len;i++,pos+=2) {
        PTR(out+pos)[0]=prefix[i]; PTR(out+pos)[1]=0;
    }
    while (depth && pos+2<=len) {
        B *nk=parts[--depth];
        PTR(out+pos)[0]='\\'; PTR(out+pos)[1]=0; pos+=2;
        U width=(nk[2]&32)?1:2;
        for (U i=0;i<u16(nk+72) && pos+2<=len;i+=width,pos+=2) {
            PTR(out+pos)[0]=nk[76+i]; PTR(out+pos)[1]=width==1?0:nk[77+i];
        }
    }
    fprintf(stderr,"P%u registry name bytes=%u capacity=%u\n",WORD(TEB+32),bytes,len);
    return len<bytes+4?0x80000005:0;
}
// NtQueryKey for the information classes callers use to size enumeration buffers.
static U query_key(Key k,U *a) {
    U cls=a[1],out=a[2],len=a[3],ret=a[13]?WORD(a[13]):0;
    check(readable(a[13],4) && (!ret || writable(ret,4)),"query key arguments");
    if (cls==3) return query_key_name(k,out,len,ret);
    B *nk=k.nk;
    int compact=nk[2]&32;
    U name=u16(nk+72)*(compact?2:1);
    U subs=0,maxname=u32(nk+52),maxclass=u32(nk+56),maxvname,maxvdata,values=value_stats(k,&maxvname,&maxvdata);
    for (B *child;(child=nth_child(k,subs));subs++) {
        U n=u16(child+72)*((child[2]&32)?2:1);
        if (n>maxname) maxname=n;
    }
    U need,v[11]={0};
    memcpy(v,nk+4,8);
    if (cls==0) { need=16+name; v[3]=name; }
    else if (cls==2) { need=44; v[3]=44; v[4]=0; v[5]=subs; v[6]=maxname; v[7]=maxclass; v[8]=values; v[9]=maxvname; v[10]=maxvdata; }
    else if (cls==4) { need=36; v[2]=subs; v[3]=maxname; v[4]=values; v[5]=maxvname; v[6]=maxvdata; v[7]=name; }
    else return 0xc0000003;
    if (ret) WORD(ret)=need;
    if (len<need) return cls==0 && len>=16 ? 0x80000005 : 0xc0000023;
    check(writable(out,need),"key information");
    if (cls==2) v[2]=0; // TitleIndex
    if (cls==4) { v[2]=subs; }
    memset(PTR(out),0,need);
    if (cls==0) {
        memcpy(PTR(out),v,16);
        if (compact) for (U i=0;i<name;i++) PTR(out+16)[i]=(i&1)?0:nk[76+i/2]; else memcpy(PTR(out+16),nk+76,name);
    } else if (cls==2) {
        U f[11]={v[0],v[1],0,44,0,subs,maxname,maxclass,values,maxvname,maxvdata};
        memcpy(PTR(out),f,44);
    } else {
        U f[9]={v[0],v[1],0,subs,maxname,values,maxvname,maxvdata,name};
        memcpy(PTR(out),f,36);
    }
    return 0;
}

/* RM820's device-local WPCRITICAL logon isn't provisioned in this disposable
 * session. Give selected UI services a built-in guest service identity.
 * Install before SMSS starts, so SCM and the host see the same overlay. */
static void seed_ui_service(const char *name,const char *user) {
    Key services=child_key(child_key(root_key(hives),control_set),"Services");
    Key key=child_key(services,name);
    if (!key.nk) return;
    B *v=value(key,"ObjectName",0);
    const char *alias="NT AUTHORITY\\LocalService";
    U len=2*(strlen(user)+1);
    if (!v || u32(v+4)!=len || u32(v+12)!=1 ||
        !equal_name(value_data(key,v,len),len/2-1,user)) return;
    check(nchanges<NCHANGES,"registrar overlay");
    Change *c=changes+nchanges++;
    c->key=key_id(key); c->original=(U)(v-key.h->data);
    c->present=c->type=1;
    strcpy(c->name,"ObjectName");
    c->len=2*(strlen(alias)+1);
    for (U j=0;alias[j];j++) c->data[2*j]=alias[j];
    fprintf(stderr,"%s guest identity %s (volatile)\n",name,alias);
}

/* Profile lookup for the UI services running as guest LocalService. */
static void seed_ui_profile(const char *sid,const char *dir) {
    Key key=root_key(hives+1);
    const char *path[]={"Microsoft","Windows NT","CurrentVersion","ProfileList",sid};
    for (U i=0;i<5;i++) {
        Key next=child_key(key,path[i]);
        if (!next.nk) {
            check(session->nvkeys<NVKEYS,"UI profile key capacity");
            VKey *v=session->vkeys+session->nvkeys++;
            v->parent=key_id(key); v->live=1;
            memcpy(v->nk,"nk",2); v->nk[2]=32;
            v->nk[72]=strlen(path[i]); strcpy((char *)v->nk+76,path[i]);
            next=(Key){key.h,v->nk};
        }
        key=next;
    }
    if (value(key,"ProfileImagePath",0) || changed(key,"ProfileImagePath",NULL)) return;
    check(nchanges<NCHANGES,"UI profile value capacity");
    Change *c=changes+nchanges++;
    c->key=key_id(key); c->present=1; c->type=2;
    strcpy(c->name,"ProfileImagePath");

    c->len=2*(strlen(dir)+1);
    for (U j=0;dir[j];j++) c->data[2*j]=dir[j];
}

/* Auto-start RPC-triggered UI services in --boot-ui mode (ETW trigger delivery pending). */
static void seed_ui_start(const char *name,U start) {
    Key services=child_key(child_key(root_key(hives),control_set),"Services");
    Key key=child_key(services,name);
    if (!key.nk) return;
    B *v=value(key,"Start",0);
    if (!v || u32(v+12)!=4) return;
    if (changed(key,"Start",NULL)) return;
    check(nchanges<NCHANGES,"UI start overlay");
    Change *c=changes+nchanges++;
    c->key=key_id(key); c->original=(U)(v-key.h->data);
    c->present=1; c->type=4; c->len=4;
    strcpy(c->name,"Start");
    memcpy(c->data,&start,4);
    fprintf(stderr,"%s Start=%u (volatile)\n",name,start);
}
