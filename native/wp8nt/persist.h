/* Persistent bytes have a separate backing file. Child processes remap the
 * same page-aligned range after exec. Kernel objects stay in the memfd. */
#include <sys/file.h>
#include <errno.h>
#define SAVE_START offsetof(Session,created)
#define SAVE_SIZE (offsetof(Session,csr_dirs)-SAVE_START)
#define SAVE_FD 91
static int overlay_dir(const char *disk,char path[256]) {
    check(snprintf(path,256,"%s.wp8-state",disk)<248,"overlay path too long");
    int fresh=mkdir(path,0700)==0;
    int d=open(path,O_DIRECTORY|O_NOFOLLOW|O_RDONLY);
    check(d>=0 && !flock(d,LOCK_EX|LOCK_NB),"overlay busy or unavailable");
    int marker=openat(d,"runner-v1",O_RDONLY|O_NOFOLLOW|(fresh?O_CREAT|O_EXCL:0),0600);
    check(marker>=0,"unknown overlay directory");
    close(marker);
    return d;
}
static void empty_data(int dir) {
    DIR *dp=fdopendir(dir);
    check(dp!=NULL,"opening reset directory");
    struct dirent *e;
    while ((e=readdir(dp))) {
        char *name=e->d_name;
        if (!strcmp(name,".") || !strcmp(name,"..")) continue;
        int child=openat(dir,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
        if (child>=0) empty_data(child);
        check(!unlinkat(dir,name,child>=0?AT_REMOVEDIR:0),"reset data entry");
    }
    closedir(dp);
}
static void reset_tree(int d,const char *name) {
    int sub=openat(d,name,O_DIRECTORY|O_NOFOLLOW|O_RDONLY);
    if (sub>=0) {
        empty_data(sub);
        check(!unlinkat(d,name,AT_REMOVEDIR),"reset data tree");
    } else check(errno==ENOENT,"invalid guest directory");
}
static int reset_overlay(const char *disk) {
    char path[256];
    check(!access(disk,R_OK),"missing disk");
    int d=overlay_dir(disk,path);
    reset_tree(d,"Data");
    reset_tree(d,"Boot");
    check(!unlinkat(d,"overlay.bin",0) || errno==ENOENT,"reset overlay");
    close(d);
    puts("WP8_RESET_OK");
    return 0;
}
static void map_overlay(void) {
    void *start=(B *)session+SAVE_START;
    check(mmap(start,SAVE_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,SAVE_FD,4096)==start,"overlay mapping");
}
static void open_overlay(const char *disk) {
    char path[256];
    int d=overlay_dir(disk,path);
    // Keep the directory lock across exec for the lifetime of every worker.
    check(dup2(d,92)==92,"overlay lock");
    if (d!=92) close(d);
    int fd=openat(92,"overlay.bin",O_RDWR|O_CREAT|O_NOFOLLOW,0600);
    struct stat st;
    check(fd>=0 && !fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_nlink==1,"overlay file");
    B id[32]="WP8-RM820-v1",saved[32];
    read_at(512+56,id+16,16);
    if (!st.st_size) {
        check(!ftruncate(fd,4096+SAVE_SIZE) && pwrite(fd,id,sizeof id,0)==sizeof id,"initialize overlay");
    } else {
        check(st.st_size==4096+SAVE_SIZE && pread(fd,saved,sizeof saved,0)==sizeof saved &&
              !memcmp(id,saved,sizeof id),"incompatible overlay, use --reset");
    }
    check(dup2(fd,SAVE_FD)==SAVE_FD,"overlay descriptor");
    if (fd!=SAVE_FD) close(fd);
    check(!mkdirat(92,"Data",0700) || errno==EEXIST,"create Data");
    int sub=openat(92,"Data",O_DIRECTORY|O_NOFOLLOW|O_RDONLY);
    check(sub>=0,"invalid Data");
    close(sub);
    snprintf(session->data_root,sizeof session->data_root,"%s/Data",path);
    reset_tree(92,"Boot");
    if (st.st_size) {
        session->persistent=2;
        snprintf(session->data_root,sizeof session->data_root,"%s/Boot",path);
        fprintf(stderr,"WP8 preparing saved session\n");
        return;
    }
    session->persistent=1;
    map_overlay();
    check(nchanges<=NCHANGES && session->nvkeys<=NVKEYS && session->ndead<=256 &&
          ndirs<=NPROFILES && session->nprofile_data<=NPROFILE_DATA,"invalid overlay counters");

    for (U j=0;j<ndirs;j++) directories[j].position=directories[j].open=0;
    fprintf(stderr,"WP8 overlay loaded values=%u keys=%u profiles=%u\n",nchanges,session->nvkeys,ndirs);
}
static void attach_overlay(const char *disk,U pid) {
    U mode=__atomic_load_n(&session->persistent,__ATOMIC_ACQUIRE);
    if (mode==2 && pid==MOBILEUI_PID) {
        map_overlay();
        check(nchanges<=NCHANGES && session->nvkeys<=NVKEYS && ndirs<=NPROFILES &&
              session->nprofile_data<=NPROFILE_DATA && session->ndead<=256,"invalid saved guest");
        for (U i=0;i<ndirs;i++) directories[i].open=directories[i].position=0;
        snprintf(session->data_root,sizeof session->data_root,"%s.wp8-state/Data",disk);
        __atomic_store_n(&session->persistent,3,__ATOMIC_RELEASE);
        fprintf(stderr,"WP8 resumed values=%u keys=%u profiles=%u\n",nchanges,session->nvkeys,ndirs);
    } else if (mode==1 || mode==3) map_overlay();
}
