/*
 * k32_file.c - kernel32 files, directories, find, mappings, console handles, paths.
 *
 * Path model: the game sees itself installed at C:\Game (GetModuleFileName,
 * current directory). C:\Game\... maps to w64_gamedir, every other C:\ path to
 * w64_userdir/C/..., and an absolute host path ("/...", which SDL_GetBasePath /
 * SDL_GetPrefPath hand out) is used as is. Lookups fall back to a
 * case-insensitive walk, as NTFS would match.
 */
#define _GNU_SOURCE
#include "w64.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <strings.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

char w64_gamedir[1024] = ".";
char w64_userdir[1024] = "./user";
static const char *VGAME = "C:\\Game";
static char g_cwd[1024] = "C:\\Game";
static pthread_mutex_t g_cwd_mu = PTHREAD_MUTEX_INITIALIZER;
static void full_path(const char *in, char *out, size_t cap);

#define INVALID_HANDLE ((uint64_t)-1)
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_HANDLE 6
#define ERROR_NO_MORE_FILES 18
#define ERROR_FILE_EXISTS 80
#define ERROR_ALREADY_EXISTS 183
#define ERROR_DIR_NOT_EMPTY 145

/* ------------------------------------------------------------------ paths */
static int ieq_prefix(const char *s, const char *p)
{
    for (; *p; s++, p++) {
        char a = *s, b = *p;
        if (a == '\\') a = '/';
        if (b == '\\') b = '/';
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return 0;
    }
    return 1;
}

/* resolve each component case-insensitively when the exact path does not exist */
static void ci_resolve(char *p)
{
    struct stat st;
    if (!*p || lstat(p, &st) == 0) return;
    char out[2048];
    size_t on = 0;
    const char *s = p;
    if (*s == '/') { out[on++] = '/'; s++; }
    out[on] = 0;
    while (*s) {
        const char *e = strchr(s, '/');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        char comp[512];
        if (n >= sizeof comp) return;
        memcpy(comp, s, n); comp[n] = 0;
        char trial[2048];
        snprintf(trial, sizeof trial, "%s%s", out, comp);
        if (lstat(trial, &st) != 0) {
            DIR *d = opendir(on ? out : ".");
            int found = 0;
            if (d) {
                struct dirent *de;
                while ((de = readdir(d)))
                    if (!strcasecmp(de->d_name, comp)) { snprintf(comp, sizeof comp, "%s", de->d_name); found = 1; break; }
                closedir(d);
            }
            if (!found) return;     /* leave the original; caller gets ENOENT */
        }
        on += (size_t)snprintf(out + on, sizeof out - on, "%s%s", comp, e ? "/" : "");
        if (!e) break;
        s = e + 1;
    }
    snprintf(p, 1024, "%s", out);
}


/* Persistent byte-identical PAK cache. Copies archives without unpacking.
 * A cache file becomes visible only after complete copy + fsync + atomic rename.
 */
#define W64_PAK_DISK_MAX_FILES 512
/* Hard cap for the persistent byte-identical PAK cache: 5 GiB. */
#define W64_PAK_DISK_MAX_BYTES (5ull << 30)
#define W64_PAK_DISK_RESERVE (512ull << 20)
#define W64_PAK_DISK_CHUNK (1u << 20)
typedef struct { char source[1024], cached[1200]; uint64_t size; int valid; } pak_disk_entry_t;
static pak_disk_entry_t g_pak_disk_entries[W64_PAK_DISK_MAX_FILES];
static size_t g_pak_disk_count;
static pthread_mutex_t g_pak_disk_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_pak_disk_prepared;
/* Publish the lookup table only after the background scan/copies finish. */
static int g_pak_disk_ready;

static uint64_t pak_disk_hash(const char *s, const struct stat *st)
{
    uint64_t h=1469598103934665603ull;
    for (;*s;++s) { h^=(uint8_t)*s; h*=1099511628211ull; }
#define PH(v) do { uint64_t x=(uint64_t)(v); for(int k=0;k<8;k++){h^=(uint8_t)x;h*=1099511628211ull;x>>=8;} } while(0)
    PH(st->st_dev); PH(st->st_ino); PH(st->st_size); PH(st->st_mtim.tv_sec);
    PH(st->st_mtim.tv_nsec); PH(st->st_ctim.tv_sec); PH(st->st_ctim.tv_nsec);
#undef PH
    return h;
}
static void pak_disk_mkdirs(const char *p)
{
    char t[1400]; snprintf(t,sizeof t,"%s",p);
    for(char *q=t+1;*q;q++) if(*q=='/'){*q=0;mkdir(t,0700);*q='/';}
    mkdir(t,0700);
}
static int pak_disk_write_all(int fd,const void *buf,size_t n)
{
    const uint8_t *p=buf;
    while(n){ssize_t k=write(fd,p,n);if(k<0&&errno==EINTR)continue;if(k<=0)return -1;p+=k;n-=(size_t)k;}
    return 0;
}
static int pak_disk_meta_ok(const char *path,const char *want)
{
    int fd=open(path,O_RDONLY|O_CLOEXEC);if(fd<0)return 0;
    char b[1400];ssize_t n;do{n=read(fd,b,sizeof b-1);}while(n<0&&errno==EINTR);close(fd);
    if(n<0)return 0;b[n]=0;return !strcmp(b,want);
}
static int pak_disk_copy(const char *src,const char *dst,const char *meta,const char *mt,const struct stat *orig)
{
    char tmp[1400],mpt[1400];snprintf(tmp,sizeof tmp,"%s.tmp.%ld",dst,(long)getpid());
    snprintf(mpt,sizeof mpt,"%s.tmp.%ld",meta,(long)getpid());
    int in=open(src,O_RDONLY|O_CLOEXEC);if(in<0)return -1;
    struct stat st;
    if(fstat(in,&st)||st.st_dev!=orig->st_dev||st.st_ino!=orig->st_ino||st.st_size!=orig->st_size
       ||st.st_mtim.tv_sec!=orig->st_mtim.tv_sec||st.st_mtim.tv_nsec!=orig->st_mtim.tv_nsec
       ||st.st_ctim.tv_sec!=orig->st_ctim.tv_sec||st.st_ctim.tv_nsec!=orig->st_ctim.tv_nsec){close(in);return -1;}
    int out=open(tmp,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);if(out<0){close(in);return -1;}
    uint8_t *buf=malloc(W64_PAK_DISK_CHUNK);if(!buf){close(in);close(out);unlink(tmp);return -1;}
    uint64_t copied=0;int bad=0;
    for(;;){ssize_t n=read(in,buf,W64_PAK_DISK_CHUNK);if(n<0&&errno==EINTR)continue;
        if(n<0){bad=1;break;}if(!n)break;if(pak_disk_write_all(out,buf,(size_t)n)){bad=1;break;}copied+=(uint64_t)n;}
    free(buf);struct stat after;
    if(fstat(in,&after)||after.st_dev!=orig->st_dev||after.st_ino!=orig->st_ino||after.st_size!=orig->st_size
       ||after.st_mtim.tv_sec!=orig->st_mtim.tv_sec||after.st_mtim.tv_nsec!=orig->st_mtim.tv_nsec
       ||after.st_ctim.tv_sec!=orig->st_ctim.tv_sec||after.st_ctim.tv_nsec!=orig->st_ctim.tv_nsec
       ||copied!=(uint64_t)orig->st_size)bad=1;
    if(!bad&&fsync(out))bad=1;close(in);if(close(out))bad=1;
    if(bad||rename(tmp,dst)){unlink(tmp);return -1;}
    int mf=open(mpt,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
    if(mf<0||pak_disk_write_all(mf,mt,strlen(mt))||fsync(mf)){
        if(mf>=0)close(mf);unlink(mpt);unlink(meta);return -1;}
    if(close(mf)||rename(mpt,meta)){unlink(mpt);unlink(meta);return -1;}
    char parent[1400];snprintf(parent,sizeof parent,"%s",dst);
    char *slash=strrchr(parent,'/');
    if(slash){*slash=0;int dfd=open(parent,O_RDONLY|O_DIRECTORY|O_CLOEXEC);if(dfd>=0){int sync_error=fsync(dfd);close(dfd);if(sync_error){unlink(meta);return -1;}}}
    return 0;
}
static int pak_disk_ext(const char *n){size_t z=strlen(n);return z>=4&&!strcasecmp(n+z-4,".pak");}
static void pak_disk_scan(const char *dir,unsigned depth,uint64_t *sum)
{
    if(depth>16||g_pak_disk_count>=W64_PAK_DISK_MAX_FILES)return;
    DIR *d=opendir(dir);if(!d)return;struct dirent *de;
    while((de=readdir(d))&&g_pak_disk_count<W64_PAK_DISK_MAX_FILES){
        if(!strcmp(de->d_name,".")||!strcmp(de->d_name,".."))continue;
        char p[1200];int n=snprintf(p,sizeof p,"%s/%s",dir,de->d_name);if(n<=0||(size_t)n>=sizeof p)continue;
        struct stat st;if(lstat(p,&st))continue;
        if(S_ISDIR(st.st_mode)){pak_disk_scan(p,depth+1,sum);continue;}
        if(!S_ISREG(st.st_mode)||!pak_disk_ext(de->d_name)||st.st_size<0)continue;
        if(UINT64_MAX-*sum<(uint64_t)st.st_size)*sum=UINT64_MAX;
        else *sum+=(uint64_t)st.st_size;
        pak_disk_entry_t *entry=&g_pak_disk_entries[g_pak_disk_count++];
        snprintf(entry->source,sizeof entry->source,"%s",p);
        entry->size=(uint64_t)st.st_size;
    }closedir(d);
}
static int pak_disk_largest_first(const void *a,const void *b)
{
    const pak_disk_entry_t *x=a,*y=b;
    return x->size<y->size?1:(x->size>y->size?-1:0);
}
static int pak_disk_keep_file(const char *path)
{
    for(size_t i=0;i<g_pak_disk_count;i++){
        const char *base=g_pak_disk_entries[i].cached;
        if(base[0]&&!strcmp(path,base))return 1;
        if(base[0]){char m[1400];snprintf(m,sizeof m,"%s.meta",base);if(!strcmp(path,m))return 1;}
    }
    return 0;
}
static void pak_disk_prune(const char *root)
{
    DIR *d=opendir(root);if(!d)return;struct dirent *de;unsigned removed=0;
    while((de=readdir(d))){
        if(!strcmp(de->d_name,".")||!strcmp(de->d_name,".."))continue;
        char p[1400];snprintf(p,sizeof p,"%s/%s",root,de->d_name);
        struct stat st;if(lstat(p,&st)||!S_ISREG(st.st_mode))continue;
        if(!pak_disk_keep_file(p)&&!unlink(p))removed++;
    }
    closedir(d);
    if(removed)w64_log("[pak-disk-cache] pruned %u stale cache files",removed);
}
static void pak_disk_prepare(void)
{
    pthread_mutex_lock(&g_pak_disk_mu);
    if(g_pak_disk_prepared){pthread_mutex_unlock(&g_pak_disk_mu);return;}
    g_pak_disk_prepared=1;
    pthread_mutex_unlock(&g_pak_disk_mu);

    char root[1200];
    snprintf(root,sizeof root,"%s/pak_disk_cache",w64_userdir);
    pak_disk_mkdirs(root);
    uint64_t total=0;
    pak_disk_scan(w64_gamedir,0,&total);
    if(!g_pak_disk_count){w64_log("[pak-disk-cache] no PAK files found");return;}
    /* A game can contain more than 5 GiB of PAKs. Keep the largest
     * useful archives that fit instead of disabling the entire cache. */
    uint64_t missing=0, cached_bytes=0;
    for(size_t i=0;i<g_pak_disk_count;i++){
        pak_disk_entry_t *e=&g_pak_disk_entries[i];
        struct stat st,cs;
        if(stat(e->source,&st)||!S_ISREG(st.st_mode))continue;
        uint64_t key=pak_disk_hash(e->source,&st);
        char dst[1400],meta[1440],want[1400];
        snprintf(dst,sizeof dst,"%s/%016llx.pak",root,(unsigned long long)key);
        snprintf(meta,sizeof meta,"%s.meta",dst);
        snprintf(e->cached,sizeof e->cached,"%s",dst);
        snprintf(want,sizeof want,"v1\n%s\n%llu\n%lld\n%lld.%ld\n%lld.%ld\n",
            e->source,(unsigned long long)st.st_size,(long long)st.st_ino,
            (long long)st.st_mtim.tv_sec,st.st_mtim.tv_nsec,
            (long long)st.st_ctim.tv_sec,st.st_ctim.tv_nsec);
        if(!stat(dst,&cs)&&S_ISREG(cs.st_mode)&&cs.st_size==st.st_size&&pak_disk_meta_ok(meta,want)){
            e->valid=1;
            cached_bytes+=(uint64_t)st.st_size;
        }else{
            unlink(dst);
            unlink(meta);
            e->valid=0;
            if(UINT64_MAX-missing<(uint64_t)st.st_size)missing=UINT64_MAX;
            else missing+=(uint64_t)st.st_size;
        }
    }

    /* Enforce the new cap on pre-existing caches as well. Largest validated
     * archives win; entries beyond 5 GiB are removed before publishing lookup. */
    qsort(g_pak_disk_entries,g_pak_disk_count,sizeof(g_pak_disk_entries[0]),pak_disk_largest_first);
    cached_bytes=0;
    for(size_t i=0;i<g_pak_disk_count;i++){
        pak_disk_entry_t *e=&g_pak_disk_entries[i];
        if(!e->valid)continue;
        if(e->size>W64_PAK_DISK_MAX_BYTES-cached_bytes){
            char meta[1400];
            snprintf(meta,sizeof meta,"%s.meta",e->cached);
            unlink(e->cached);
            unlink(meta);
            e->valid=0;
            continue;
        }
        cached_bytes+=e->size;
    }
    pak_disk_prune(root);

    struct statvfs sv;
    if(statvfs(w64_userdir,&sv)){
        w64_log("[pak-disk-cache] reuse-only: free-space query failed");
    }else{
        uint64_t freeb=(uint64_t)sv.f_bavail*(uint64_t)sv.f_frsize;
        uint64_t free_budget=freeb>W64_PAK_DISK_RESERVE?freeb-W64_PAK_DISK_RESERVE:0;
        uint64_t cap_budget=W64_PAK_DISK_MAX_BYTES-cached_bytes;
        uint64_t budget=free_budget<cap_budget?free_budget:cap_budget;
        w64_log("[pak-disk-cache] partial mode: source=%llu MiB cached=%llu MiB missing=%llu MiB budget=%llu MiB cap=5120 MiB reserve=512 MiB",
            (unsigned long long)(total>>20),(unsigned long long)(cached_bytes>>20),
            (unsigned long long)(missing>>20),(unsigned long long)(budget>>20));
        for(size_t i=0;i<g_pak_disk_count;i++){
            pak_disk_entry_t *e=&g_pak_disk_entries[i];
            if(e->valid)continue;
            struct stat st;
            if(stat(e->source,&st)||!S_ISREG(st.st_mode))continue;
            uint64_t size=(uint64_t)st.st_size;
            if(size>budget){
                w64_log("[pak-disk-cache] skip no-space/cap %s (%llu MiB, budget %llu MiB)",
                    e->source,(unsigned long long)(size>>20),(unsigned long long)(budget>>20));
                continue;
            }
            /* Recheck live free space before each copy; the 5 GiB cap is also
             * decremented so concurrent storage changes cannot exceed either budget. */
            if(statvfs(w64_userdir,&sv))break;
            freeb=(uint64_t)sv.f_bavail*(uint64_t)sv.f_frsize;
            uint64_t live_budget=freeb>W64_PAK_DISK_RESERVE?freeb-W64_PAK_DISK_RESERVE:0;
            if(size>live_budget){budget=live_budget<budget?live_budget:budget;continue;}
            uint64_t key=pak_disk_hash(e->source,&st);
            char dst[1400],meta[1440],want[1400];
            snprintf(dst,sizeof dst,"%s/%016llx.pak",root,(unsigned long long)key);
            snprintf(meta,sizeof meta,"%s.meta",dst);
            snprintf(want,sizeof want,"v1\n%s\n%llu\n%lld\n%lld.%ld\n%lld.%ld\n",
                e->source,(unsigned long long)st.st_size,(long long)st.st_ino,
                (long long)st.st_mtim.tv_sec,st.st_mtim.tv_nsec,
                (long long)st.st_ctim.tv_sec,st.st_ctim.tv_nsec);
            if(pak_disk_copy(e->source,dst,meta,want,&st)){
                w64_log("[pak-disk-cache] copy failed; using original: %s",e->source);
                continue;
            }
            snprintf(e->cached,sizeof e->cached,"%s",dst);
            e->valid=1;
            budget-=size;
            w64_log("[pak-disk-cache] ready %s (%llu MiB remaining budget)",
                e->source,(unsigned long long)(budget>>20));
        }
    }
    size_t ready=0;
    for(size_t i=0;i<g_pak_disk_count;i++)if(g_pak_disk_entries[i].valid)ready++;
    w64_log("[pak-disk-cache] complete ready=%zu/%zu; others use original storage",ready,g_pak_disk_count);
    pthread_mutex_lock(&g_pak_disk_mu);
    g_pak_disk_ready=1;
    pthread_mutex_unlock(&g_pak_disk_mu);
}
void w64_pak_disk_cache_prepare(void){pak_disk_prepare();}

/* Remove byte-identical copies left by older builds that performed full-file
 * PAK duplication. This directory is private runtime cache data, never source
 * game content. Only regular files are unlinked; symlinks and subdirectories
 * are left untouched. */
void w64_pak_disk_cache_cleanup(void)
{
    char root[1200];
    int n = snprintf(root, sizeof(root), "%s/pak_disk_cache", w64_userdir);
    if (n <= 0 || (size_t)n >= sizeof(root)) return;
    DIR *d = opendir(root);
    if (!d) return;
    struct dirent *de;
    unsigned removed = 0;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char path[1500];
        n = snprintf(path, sizeof(path), "%s/%s", root, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(path)) continue;
        struct stat st;
        if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (unlink(path) == 0) removed++;
    }
    closedir(d);
    if (rmdir(root) == 0) {
        w64_log("[pak-disk-cache] removed obsolete cache directory and %u stale files", removed);
    } else if (removed) {
        w64_log("[pak-disk-cache] removed %u obsolete cache files", removed);
    }
}
static int pak_disk_lookup(const char *src,char *out,size_t cap)
{
    int ok=0;pthread_mutex_lock(&g_pak_disk_mu);
    if(g_pak_disk_ready) for(size_t i=0;i<g_pak_disk_count;i++)if(g_pak_disk_entries[i].valid&&!strcmp(g_pak_disk_entries[i].source,src)){
        snprintf(out,cap,"%s",g_pak_disk_entries[i].cached);ok=1;break;}
    pthread_mutex_unlock(&g_pak_disk_mu);return ok;
}


void w64_host_path(const char *win, char *out, size_t cap)
{
    char tmp[1024], norm[1024];
    const char *s = win;
    if (!strncmp(s, "\\\\?\\", 4) || !strncmp(s, "//?/", 4)) s += 4;
    if (s[0] == '/' && s[1] != '/') {
        snprintf(tmp, sizeof tmp, "%s", s);
    } else {
        full_path(s, norm, sizeof norm);
        if (norm[0] == '/') {
            snprintf(tmp, sizeof tmp, "%s", norm);
        } else if (ieq_prefix(norm, VGAME) && (norm[7] == 0 || norm[7] == '\\' || norm[7] == '/')) {
            snprintf(tmp, sizeof tmp, "%s%s", w64_gamedir, norm + 7);
        } else if (norm[0] && norm[1] == ':') {
            snprintf(tmp, sizeof tmp, "%s/%c%s", w64_userdir, (norm[0] & ~32), norm + 2);
        } else {
            snprintf(tmp, sizeof tmp, "%s/%s", w64_gamedir, norm);
        }
    }
    for (char *p = tmp; *p; p++) if (*p == '\\') *p = '/';
    /* collapse "//" and "/./" */
    char *w = tmp;
    for (char *r = tmp; *r; ) {
        if (r[0] == '/' && r[1] == '/') { r++; continue; }
        if (r[0] == '/' && r[1] == '.' && (r[2] == '/' || !r[2])) { r += 2; continue; }
        *w++ = *r++;
    }
    *w = 0;
    ci_resolve(tmp);
    /* Overlay check: any file previously written under C:\Game\... lives in <userdir>/game_overlay/ */
    if (w64_userdir[0] && w64_gamedir[0]) {
        size_t gl = strlen(w64_gamedir);
        if (!strncmp(tmp, w64_gamedir, gl) && (tmp[gl] == '/' || tmp[gl] == 0)) {
            char ov[1400];
            snprintf(ov, sizeof ov, "%s/game_overlay%s", w64_userdir, tmp + gl);
            struct stat ovst;
            if (lstat(ov, &ovst) == 0) {
                snprintf(out, cap, "%s", ov);
                return;
            }
        }
    }
    if (pak_disk_lookup(tmp, out, cap)) return;
    snprintf(out, cap, "%s", tmp);
}

static void host_path_w(const uint16_t *wn, char *out, size_t cap)
{
    char *u = w16_to_utf8(wn, -1);
    w64_host_path(u, out, cap);
    free(u);
}

static void mkdirs_for(const char *path)
{
    char t[1024];
    snprintf(t, sizeof t, "%s", path);
    for (char *p = t + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(t, 0777); *p = '/'; }
}

static uint32_t errno_to_win(int e)
{
    switch (e) {
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EACCES: case EPERM: case EROFS: return ERROR_ACCESS_DENIED;
    case EEXIST: return ERROR_FILE_EXISTS;
    case ENOTEMPTY: return ERROR_DIR_NOT_EMPTY;
    }
    return 31; /* ERROR_GEN_FAILURE */
}

/* ------------------------------------------------------------------ file objects */
typedef struct {
    int fd;
    int is_dir;
    int std;
    char path[1024];
    DIR *dirp;
    pthread_mutex_t read_mu;
    /* Adaptive package-file readahead state. Atomic because a file handle may
     * be shared by several guest threads issuing overlapped reads. */
    off_t last_read_end;
    uint64_t last_read_tid;
    int sequential_hint;
    off_t last_prefetch_end;
} fobj_t;
#define STD_IN  0x00000000F0000010ull
#define STD_OUT 0x00000000F0000014ull
#define STD_ERR 0x00000000F0000018ull

static fobj_t g_std[3] = {
    { .fd = 0, .std = 1, .path = "stdin", .read_mu = PTHREAD_MUTEX_INITIALIZER },
    { .fd = 1, .std = 1, .path = "stdout", .read_mu = PTHREAD_MUTEX_INITIALIZER },
    { .fd = 2, .std = 1, .path = "stderr", .read_mu = PTHREAD_MUTEX_INITIALIZER }
};

static fobj_t *fobj(uint64_t h)
{
    if (h == STD_IN) return &g_std[0];
    if (h == STD_OUT) return &g_std[1];
    if (h == STD_ERR) return &g_std[2];
    return w64_handle_get(h, H_FILE);
}

/* Bounded host workers for large Win32 OVERLAPPED PAK reads. The file
 * descriptor is duplicated per request so CloseHandle cannot invalidate an
 * in-flight read. Guest buffers and OVERLAPPED blocks remain owned by the
 * caller until its completion event is signaled, as required by Win32. */
#define W64_ASYNC_READ_WORKERS 2
#define W64_ASYNC_READ_QUEUE_LIMIT 64
/* Speculative cache warming is deliberately shallow: it must never occupy
 * demand-read workers or build a backlog on removable game storage. */
#define W64_ASYNC_PREFETCH_QUEUE_LIMIT 1
#define ERROR_IO_PENDING 997

typedef struct async_read_req {
    int fd;
    void *buffer;
    uint32_t size;
    off_t offset;
    uint64_t overlapped;
    uint64_t event;
    int prefetch_only;
    dev_t prefetch_dev;
    ino_t prefetch_ino;
    struct async_read_req *next;
} async_read_req_t;

static pthread_once_t g_async_read_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_async_read_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_async_read_cv = PTHREAD_COND_INITIALIZER;
static async_read_req_t *g_async_read_head, *g_async_read_tail;
static unsigned g_async_read_queued;
static unsigned g_async_read_prefetch_queued;
static unsigned g_async_read_prefetch_active;
static unsigned g_async_read_active;
static unsigned g_async_prefetch_completed;
static int g_async_read_ready;
static int g_async_prefetch_ready;

/* Bounded in-process cache for immutable PAK read blocks. This caches the
 * compressed package bytes at the Win32 file-I/O boundary, before RE Engine
 * decompresses them. It avoids repeated storage/FUSE reads, but deliberately
 * does not pretend to bypass the game's decompressor. */
/* Keep a conservative hot-block working set. The OS page cache already handles
 * repeated reads from app-private/internal game folders; large native PAK caches
 * compete with DXVK and immutable texture resources for the same device RAM.
 * Recent Adreno 740 traces show the best reuse for requests below 64 KiB. Cache
 * those on first touch as probationary LRU entries, then promote them to the
 * protected hot tier on a real hit. Larger requests retain repeat-before-admit. */
/* Split the RAM budget into a non-evicting hot tier and an ordinary LRU
 * tier. Only small blocks observed at least twice are admitted; hot entries
 * survive streaming pressure until their PAK file generation changes.
 * Keep the total bounded because this memory competes with DXVK and the game. */
extern void hp_texture_cache_trim_to(uint64_t max_bytes) __attribute__((weak));
#define W64_UNIFIED_CACHE_BUDGET (768ull << 20)
#define W64_PAK_CACHE_LIMIT (256u << 20)
#define W64_PAK_CACHE_HOT_LIMIT (64u << 20)
#define W64_PAK_CACHE_HOT_MAX_BLOCK (256u << 10)
#define W64_PAK_CACHE_MAX_BLOCK (256u << 10)
#define W64_PAK_CACHE_MIN_BLOCK (32u << 10)
#define W64_PAK_CACHE_PROBATION_MAX_BLOCK (64u << 10)
#define W64_PAK_CACHE_BUCKETS 16384u
#define W64_PAK_CACHE_GHOST_WAYS 4u

typedef struct pak_cache_ghost {
    dev_t dev;
    ino_t ino;
    off_t file_size;
    time_t mtime_sec;
    long mtime_nsec;
    time_t ctime_sec;
    long ctime_nsec;
    off_t offset;
    uint32_t size;
    int valid;
} pak_cache_ghost_t;

typedef struct pak_cache_entry {
    dev_t dev;
    ino_t ino;
    off_t file_size;
    time_t mtime_sec;
    long mtime_nsec;
    time_t ctime_sec;
    long ctime_nsec;
    off_t offset;
    uint32_t size;
    uint8_t *data;
    int pinned_hot;
    struct pak_cache_entry *prev, *next, *hash_next;
} pak_cache_entry_t;

static pthread_mutex_t g_pak_cache_mu = PTHREAD_MUTEX_INITIALIZER;
static pak_cache_entry_t *g_pak_cache_head, *g_pak_cache_tail;
static pak_cache_entry_t *g_pak_cache_buckets[W64_PAK_CACHE_BUCKETS];
/* TinyLFU-style admission history: one bounded ghost key per hash slot. A
 * first-seen streaming block is not admitted; a repeated block earns RAM
 * residency. This prevents one-pass world streaming from flushing hot data. */
static pak_cache_ghost_t g_pak_cache_ghosts[W64_PAK_CACHE_BUCKETS * W64_PAK_CACHE_GHOST_WAYS];
static uint8_t g_pak_cache_ghost_cursor[W64_PAK_CACHE_BUCKETS];
static size_t g_pak_cache_bytes, g_pak_cache_hot_bytes;
uint64_t w64_pak_cache_resident_bytes(void)
{
    uint64_t bytes;
    pthread_mutex_lock(&g_pak_cache_mu);
    bytes = g_pak_cache_bytes;
    pthread_mutex_unlock(&g_pak_cache_mu);
    return bytes;
}
/* Remember the current metadata generation per PAK inode. Without this small
 * bounded index, every cache admission scanned the complete LRU to look for
 * stale generations, making streaming inserts O(resident entries). */
#define W64_PAK_GENERATION_SLOTS 512u
typedef struct {
    dev_t dev; ino_t ino; off_t file_size;
    time_t mtime_sec, ctime_sec; long mtime_nsec, ctime_nsec;
    int valid;
} pak_generation_t;
static pak_generation_t g_pak_generations[W64_PAK_GENERATION_SLOTS];
static unsigned pak_generation_slot(dev_t dev, ino_t ino)
{
    uint64_t h = (uint64_t)dev * 0x9e3779b185ebca87ull;
    h ^= (uint64_t)ino + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return (unsigned)(h & (W64_PAK_GENERATION_SLOTS - 1u));
}
static int pak_generation_changed(const struct stat *st)
{
    unsigned first = pak_generation_slot(st->st_dev, st->st_ino);
    for (unsigned n = 0; n < W64_PAK_GENERATION_SLOTS; ++n) {
        pak_generation_t *g = &g_pak_generations[(first + n) & (W64_PAK_GENERATION_SLOTS - 1u)];
        if (!g->valid) {
            g->dev = st->st_dev; g->ino = st->st_ino; g->file_size = st->st_size;
            g->mtime_sec = st->st_mtim.tv_sec; g->mtime_nsec = st->st_mtim.tv_nsec;
            g->ctime_sec = st->st_ctim.tv_sec; g->ctime_nsec = st->st_ctim.tv_nsec;
            g->valid = 1;
            return 0;
        }
        if (g->dev == st->st_dev && g->ino == st->st_ino) {
            int changed = g->file_size != st->st_size
                || g->mtime_sec != st->st_mtim.tv_sec || g->mtime_nsec != st->st_mtim.tv_nsec
                || g->ctime_sec != st->st_ctim.tv_sec || g->ctime_nsec != st->st_ctim.tv_nsec;
            if (changed) {
                g->file_size = st->st_size;
                g->mtime_sec = st->st_mtim.tv_sec; g->mtime_nsec = st->st_mtim.tv_nsec;
                g->ctime_sec = st->st_ctim.tv_sec; g->ctime_nsec = st->st_ctim.tv_nsec;
            }
            return changed;
        }
    }
    /* Table saturation is rare; preserve correctness with the old full scan. */
    return 1;
}
static uint64_t g_pak_cache_hot_admissions, g_pak_cache_hot_invalidations;
static uint64_t g_pak_cache_hits, g_pak_cache_misses, g_pak_cache_admissions;
/* Optional PAK hot-path timing. Disabled by default; aggregates are emitted
 * outside the cache mutex to avoid making the measurement perturb itself. */
static int pak_profile_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *e = getenv("RE2_PAK_PROFILE");
        enabled = e && *e && e[0] != '0';
    }
    return enabled;
}
static uint64_t pak_profile_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static uint64_t g_pak_prof_calls, g_pak_prof_fstat_ns, g_pak_prof_lock_wait_ns;
static uint64_t g_pak_prof_lock_hold_ns, g_pak_prof_copy_ns;
static uint64_t g_pak_prof_fstat_max_ns, g_pak_prof_lock_wait_max_ns;
static uint64_t g_pak_prof_lock_hold_max_ns, g_pak_prof_copy_max_ns;

static uint64_t g_pak_cache_probationary_admissions;
static uint64_t g_pak_cache_evictions, g_pak_cache_invalidations;
/* Byte and request-size telemetry is kept under g_pak_cache_mu. This tells us
 * whether the low request hit-rate actually saves meaningful storage traffic. */
enum { PAK_SIZE_LT64K, PAK_SIZE_64_128K, PAK_SIZE_128_256K, PAK_SIZE_256_512K, PAK_SIZE_GE512K, PAK_SIZE_CLASSES };
static uint64_t g_pak_cache_size_reads[PAK_SIZE_CLASSES];
static uint64_t g_pak_cache_size_hits[PAK_SIZE_CLASSES];
static uint64_t g_pak_cache_size_read_bytes[PAK_SIZE_CLASSES];
static uint64_t g_pak_cache_size_hit_bytes[PAK_SIZE_CLASSES];
static uint64_t g_pak_cache_hit_bytes, g_pak_cache_miss_bytes;
static uint64_t g_pak_cache_stores, g_pak_cache_stored_bytes, g_pak_cache_evicted_bytes;

static unsigned pak_cache_size_class(uint32_t size)
{
    if (size < (64u << 10)) return PAK_SIZE_LT64K;
    if (size < (128u << 10)) return PAK_SIZE_64_128K;
    if (size < (256u << 10)) return PAK_SIZE_128_256K;
    if (size < (512u << 10)) return PAK_SIZE_256_512K;
    return PAK_SIZE_GE512K;
}

/* The LRU list remains responsible for eviction order. A fixed hash index
 * makes the render/resource read hot path independent of the number of
 * resident blocks (up to 1024 entries at the minimum block size). */
static unsigned pak_cache_bucket(dev_t dev, ino_t ino, off_t offset, uint32_t size)
{
    uint64_t h = (uint64_t)dev * 0x9e3779b185ebca87ull;
    h ^= (uint64_t)ino + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    h ^= (uint64_t)offset + 0x517cc1b727220a95ull + (h << 6) + (h >> 2);
    h ^= (uint64_t)size * 0x94d049bb133111ebull;
    h ^= h >> 33;
    return (unsigned)(h & (W64_PAK_CACHE_BUCKETS - 1u));
}

static void pak_cache_unlink(pak_cache_entry_t *e)
{
    if (e->prev) e->prev->next = e->next; else g_pak_cache_head = e->next;
    if (e->next) e->next->prev = e->prev; else g_pak_cache_tail = e->prev;
    e->prev = e->next = NULL;
}

static void pak_cache_front(pak_cache_entry_t *e)
{
    e->prev = NULL;
    e->next = g_pak_cache_head;
    if (g_pak_cache_head) g_pak_cache_head->prev = e;
    else g_pak_cache_tail = e;
    g_pak_cache_head = e;
}

static void pak_cache_hash_insert(pak_cache_entry_t *e)
{
    unsigned b = pak_cache_bucket(e->dev, e->ino, e->offset, e->size);
    e->hash_next = g_pak_cache_buckets[b];
    g_pak_cache_buckets[b] = e;
}

static void pak_cache_hash_unlink(pak_cache_entry_t *e)
{
    unsigned b = pak_cache_bucket(e->dev, e->ino, e->offset, e->size);
    pak_cache_entry_t **p = &g_pak_cache_buckets[b];
    while (*p && *p != e) p = &(*p)->hash_next;
    if (*p) *p = e->hash_next;
    e->hash_next = NULL;
}

static void pak_cache_remove(pak_cache_entry_t *e)
{
    pak_cache_unlink(e);
    pak_cache_hash_unlink(e);
}

static int pak_cache_identity(int fd, struct stat *st)
{
    return fstat(fd, st) == 0 && S_ISREG(st->st_mode);
}

/* Return 1 for a RAM hit, 2 for a first-touch small block to cache in the
 * probationary LRU, 3 for a repeated miss to admit to the protected tier,
 * and 0 for a bypass/non-cacheable request. */
static int pak_cache_read(int fd, off_t offset, void *dst, uint32_t size)
{
    if (offset < 0 || size < W64_PAK_CACHE_MIN_BLOCK || size > W64_PAK_CACHE_MAX_BLOCK)
        return 0;
    const int profile = pak_profile_enabled();
    uint64_t fstat_start = profile ? pak_profile_now_ns() : 0;
    struct stat st;
    if (!pak_cache_identity(fd, &st)) return 0;
    uint64_t fstat_ns = profile ? pak_profile_now_ns() - fstat_start : 0;
    uint64_t lock_start = profile ? pak_profile_now_ns() : 0;
    int result = 0;
    const unsigned size_class = pak_cache_size_class(size);
    pthread_mutex_lock(&g_pak_cache_mu);
    uint64_t lock_acquired = profile ? pak_profile_now_ns() : 0;
    uint64_t copy_ns = 0;
    g_pak_cache_size_reads[size_class]++;
    g_pak_cache_size_read_bytes[size_class] += size;
    unsigned bucket = pak_cache_bucket(st.st_dev, st.st_ino, offset, size);
    for (pak_cache_entry_t *e = g_pak_cache_buckets[bucket]; e; e = e->hash_next) {
        if (e->dev == st.st_dev && e->ino == st.st_ino
            && e->file_size == st.st_size
            && e->mtime_sec == st.st_mtim.tv_sec
            && e->mtime_nsec == st.st_mtim.tv_nsec
            && e->ctime_sec == st.st_ctim.tv_sec
            && e->ctime_nsec == st.st_ctim.tv_nsec
            && e->offset == offset && e->size == size) {
            if (profile) {
                uint64_t copy_start = pak_profile_now_ns();
                memcpy(dst, e->data, size);
                copy_ns = pak_profile_now_ns() - copy_start;
            } else {
                memcpy(dst, e->data, size);
            }
            /* A probationary first-touch entry earns protected residency only
             * after a subsequent real read proves that it is reusable. */
            if (!e->pinned_hot && e->size <= W64_PAK_CACHE_HOT_MAX_BLOCK
                && g_pak_cache_hot_bytes + e->size <= W64_PAK_CACHE_HOT_LIMIT) {
                e->pinned_hot = 1;
                g_pak_cache_hot_bytes += e->size;
                g_pak_cache_hot_admissions++;
            }
            pak_cache_unlink(e);
            pak_cache_front(e);
            g_pak_cache_hits++;
            g_pak_cache_size_hits[size_class]++;
            g_pak_cache_size_hit_bytes[size_class] += size;
            g_pak_cache_hit_bytes += size;
            result = 1;
            break;
        }
    }
    if (!result) {
        g_pak_cache_misses++;
        g_pak_cache_miss_bytes += size;
        /* Four-way set-associative ghost history prevents unrelated PAK blocks
         * that hash to the same bucket from erasing each other's second-hit
         * admission evidence. This improves admission under multi-file streaming
         * without increasing the resident payload budget. */
        pak_cache_ghost_t *set = &g_pak_cache_ghosts[bucket * W64_PAK_CACHE_GHOST_WAYS];
        pak_cache_ghost_t *match = NULL;
        pak_cache_ghost_t *slot = NULL;
        for (unsigned way = 0; way < W64_PAK_CACHE_GHOST_WAYS; way++) {
            pak_cache_ghost_t *g = &set[way];
            if (g->valid && g->dev == st.st_dev && g->ino == st.st_ino
                && g->file_size == st.st_size
                && g->mtime_sec == st.st_mtim.tv_sec
                && g->mtime_nsec == st.st_mtim.tv_nsec
                && g->ctime_sec == st.st_ctim.tv_sec
                && g->ctime_nsec == st.st_ctim.tv_nsec
                && g->offset == offset && g->size == size) {
                match = g;
                break;
            }
            if (!g->valid && !slot) slot = g;
        }
        if (match) {
            result = 3; /* repeated miss: admit after the storage read */
            g_pak_cache_admissions++;
        } else {
            if (!slot) {
                unsigned way = g_pak_cache_ghost_cursor[bucket] % W64_PAK_CACHE_GHOST_WAYS;
                slot = &set[way];
                g_pak_cache_ghost_cursor[bucket] = (uint8_t)((way + 1u) % W64_PAK_CACHE_GHOST_WAYS);
            }
            slot->dev = st.st_dev;
            slot->ino = st.st_ino;
            slot->file_size = st.st_size;
            slot->mtime_sec = st.st_mtim.tv_sec;
            slot->mtime_nsec = st.st_mtim.tv_nsec;
            slot->ctime_sec = st.st_ctim.tv_sec;
            slot->ctime_nsec = st.st_ctim.tv_nsec;
            slot->offset = offset;
            slot->size = size;
            slot->valid = 1;
            /* Small first-touch blocks enter the evictable probationary LRU.
             * A second read can now hit and promote them without pinning a
             * one-pass streaming block in the protected hot tier. */
            if (size <= W64_PAK_CACHE_PROBATION_MAX_BLOCK)
                result = 2;
        }
    }
    uint64_t ops = g_pak_cache_hits + g_pak_cache_misses;
    uint64_t hits = g_pak_cache_hits, misses = g_pak_cache_misses;
    uint64_t admissions = g_pak_cache_admissions;
    uint64_t probationary = g_pak_cache_probationary_admissions;
    uint64_t evictions = g_pak_cache_evictions, invalidations = g_pak_cache_invalidations;
    uint64_t hit_bytes = g_pak_cache_hit_bytes, miss_bytes = g_pak_cache_miss_bytes;
    uint64_t stores = g_pak_cache_stores, stored_bytes = g_pak_cache_stored_bytes;
    uint64_t evicted_bytes = g_pak_cache_evicted_bytes;
    uint64_t sr0 = g_pak_cache_size_reads[0], sr1 = g_pak_cache_size_reads[1];
    uint64_t sr2 = g_pak_cache_size_reads[2], sr3 = g_pak_cache_size_reads[3];
    uint64_t sr4 = g_pak_cache_size_reads[4];
    uint64_t sh0 = g_pak_cache_size_hits[0], sh1 = g_pak_cache_size_hits[1];
    uint64_t sh2 = g_pak_cache_size_hits[2], sh3 = g_pak_cache_size_hits[3];
    uint64_t sh4 = g_pak_cache_size_hits[4];
    uint64_t rb0 = g_pak_cache_size_read_bytes[0], rb1 = g_pak_cache_size_read_bytes[1];
    uint64_t rb2 = g_pak_cache_size_read_bytes[2], rb3 = g_pak_cache_size_read_bytes[3];
    uint64_t rb4 = g_pak_cache_size_read_bytes[4];
    uint64_t hb0 = g_pak_cache_size_hit_bytes[0], hb1 = g_pak_cache_size_hit_bytes[1];
    uint64_t hb2 = g_pak_cache_size_hit_bytes[2], hb3 = g_pak_cache_size_hit_bytes[3];
    uint64_t hb4 = g_pak_cache_size_hit_bytes[4];
    size_t resident_kib = g_pak_cache_bytes >> 10;
    size_t hot_resident_kib = g_pak_cache_hot_bytes >> 10;
    uint64_t hot_admissions = g_pak_cache_hot_admissions;
    uint64_t hot_invalidations = g_pak_cache_hot_invalidations;
    uint64_t prof_calls = 0, prof_fstat = 0, prof_wait = 0, prof_hold = 0, prof_copy = 0;
    uint64_t prof_fstat_max = 0, prof_wait_max = 0, prof_hold_max = 0, prof_copy_max = 0;
    if (profile) {
        uint64_t hold_ns = pak_profile_now_ns() - lock_acquired;
        g_pak_prof_calls++;
        g_pak_prof_fstat_ns += fstat_ns;
        g_pak_prof_lock_wait_ns += lock_acquired - lock_start;
        g_pak_prof_lock_hold_ns += hold_ns;
        g_pak_prof_copy_ns += copy_ns;
        if (fstat_ns > g_pak_prof_fstat_max_ns) g_pak_prof_fstat_max_ns = fstat_ns;
        if (lock_acquired - lock_start > g_pak_prof_lock_wait_max_ns) g_pak_prof_lock_wait_max_ns = lock_acquired - lock_start;
        if (hold_ns > g_pak_prof_lock_hold_max_ns) g_pak_prof_lock_hold_max_ns = hold_ns;
        if (copy_ns > g_pak_prof_copy_max_ns) g_pak_prof_copy_max_ns = copy_ns;
        if ((g_pak_prof_calls & 1023u) == 0u) {
            prof_calls = g_pak_prof_calls;
            prof_fstat = g_pak_prof_fstat_ns; prof_wait = g_pak_prof_lock_wait_ns;
            prof_hold = g_pak_prof_lock_hold_ns; prof_copy = g_pak_prof_copy_ns;
            prof_fstat_max = g_pak_prof_fstat_max_ns; prof_wait_max = g_pak_prof_lock_wait_max_ns;
            prof_hold_max = g_pak_prof_lock_hold_max_ns; prof_copy_max = g_pak_prof_copy_max_ns;
            g_pak_prof_calls = g_pak_prof_fstat_ns = g_pak_prof_lock_wait_ns = 0;
            g_pak_prof_lock_hold_ns = g_pak_prof_copy_ns = 0;
            g_pak_prof_fstat_max_ns = g_pak_prof_lock_wait_max_ns = 0;
            g_pak_prof_lock_hold_max_ns = g_pak_prof_copy_max_ns = 0;
        }
    }
    pthread_mutex_unlock(&g_pak_cache_mu);
    if (prof_calls)
        w64_log("[pak-profile] calls=%llu avg_us(fstat,lock_wait,lock_hold,memcpy)=%.2f/%.2f/%.2f/%.2f max_us=%.2f/%.2f/%.2f/%.2f",
            (unsigned long long)prof_calls,
            (double)prof_fstat / prof_calls / 1000.0, (double)prof_wait / prof_calls / 1000.0,
            (double)prof_hold / prof_calls / 1000.0, (double)prof_copy / prof_calls / 1000.0,
            (double)prof_fstat_max / 1000.0, (double)prof_wait_max / 1000.0,
            (double)prof_hold_max / 1000.0, (double)prof_copy_max / 1000.0);
    /* Never perform synchronous logging while holding the cache mutex. */
    if ((ops & 1023u) == 0u)
        w64_log("[pak-cache] reads=%llu hits=%llu misses=%llu hit_bytes=%llu miss_bytes=%llu admissions=%llu probationary=%llu stores=%llu stored_bytes=%llu evictions=%llu evicted_bytes=%llu invalidations=%llu resident=%zu KiB hot_resident=%zu KiB hot_admissions=%llu hot_invalidations=%llu size_reads=%llu/%llu/%llu/%llu/%llu size_hits=%llu/%llu/%llu/%llu/%llu size_read_bytes=%llu/%llu/%llu/%llu/%llu size_hit_bytes=%llu/%llu/%llu/%llu/%llu",
            (unsigned long long)ops, (unsigned long long)hits,
            (unsigned long long)misses, (unsigned long long)hit_bytes,
            (unsigned long long)miss_bytes, (unsigned long long)admissions,
            (unsigned long long)probationary,
            (unsigned long long)stores, (unsigned long long)stored_bytes,
            (unsigned long long)evictions, (unsigned long long)evicted_bytes,
            (unsigned long long)invalidations, resident_kib, hot_resident_kib,
            (unsigned long long)hot_admissions, (unsigned long long)hot_invalidations,
            (unsigned long long)sr0, (unsigned long long)sr1,
            (unsigned long long)sr2, (unsigned long long)sr3,
            (unsigned long long)sr4, (unsigned long long)sh0,
            (unsigned long long)sh1, (unsigned long long)sh2,
            (unsigned long long)sh3, (unsigned long long)sh4,
            (unsigned long long)rb0, (unsigned long long)rb1,
            (unsigned long long)rb2, (unsigned long long)rb3,
            (unsigned long long)rb4,
            (unsigned long long)hb0, (unsigned long long)hb1,
            (unsigned long long)hb2, (unsigned long long)hb3,
            (unsigned long long)hb4);
    return result;
}

/* Entries are detached from the shared LRU/hash under the mutex, but their
 * payloads are freed after unlock. Large streaming bursts can evict many
 * blocks; keeping allocator work outside the global read-cache lock prevents
 * unrelated demand readers from waiting on free(). The detached prev link is
 * private to this temporary list after pak_cache_remove(). */
static void pak_cache_free_detached(pak_cache_entry_t *list)
{
    while (list) {
        pak_cache_entry_t *next = list->prev;
        free(list->data);
        free(list);
        list = next;
    }
}

static void pak_cache_store(int fd, off_t offset, const void *src, uint32_t size, int pin_hot)
{
    if (offset < 0 || size < W64_PAK_CACHE_MIN_BLOCK || size > W64_PAK_CACHE_MAX_BLOCK
        || size > W64_PAK_CACHE_LIMIT)
        return;
    struct stat st;
    if (!pak_cache_identity(fd, &st)) return;
    pak_cache_entry_t *e = calloc(1, sizeof *e);
    if (!e) return;
    e->data = malloc(size);
    if (!e->data) { free(e); return; }
    memcpy(e->data, src, size);
    e->dev = st.st_dev;
    e->ino = st.st_ino;
    e->file_size = st.st_size;
    e->mtime_sec = st.st_mtim.tv_sec;
    e->mtime_nsec = st.st_mtim.tv_nsec;
    e->ctime_sec = st.st_ctim.tv_sec;
    e->ctime_nsec = st.st_ctim.tv_nsec;
    e->offset = offset;
    e->size = size;

    pak_cache_entry_t *garbage = NULL;
    pthread_mutex_lock(&g_pak_cache_mu);
    /* Stable PAK generations skip the full-LRU stale-entry scan. */
    if (pak_generation_changed(&st)) {
        for (pak_cache_entry_t *q = g_pak_cache_head, *next; q; q = next) {
            next = q->next;
            if (q->dev == e->dev && q->ino == e->ino
                && (q->file_size != e->file_size || q->mtime_sec != e->mtime_sec
                    || q->mtime_nsec != e->mtime_nsec || q->ctime_sec != e->ctime_sec
                    || q->ctime_nsec != e->ctime_nsec)) {
                pak_cache_remove(q);
                g_pak_cache_bytes -= q->size;
                if (q->pinned_hot) {
                    g_pak_cache_hot_bytes -= q->size;
                    g_pak_cache_hot_invalidations++;
                }
                g_pak_cache_invalidations++;
                q->prev = garbage;
                garbage = q;
            }
        }
    }
    unsigned bucket = pak_cache_bucket(e->dev, e->ino, e->offset, e->size);
    for (pak_cache_entry_t *q = g_pak_cache_buckets[bucket]; q; q = q->hash_next) {
        if (q->dev == e->dev && q->ino == e->ino && q->file_size == e->file_size
            && q->mtime_sec == e->mtime_sec && q->mtime_nsec == e->mtime_nsec
            && q->ctime_sec == e->ctime_sec && q->ctime_nsec == e->ctime_nsec
            && q->offset == e->offset && q->size == e->size) {
            /* Two workers may race to fill the same probationary key. Preserve
             * the stronger repeat-read decision if it arrives second. */
            if (pin_hot && !q->pinned_hot && q->size <= W64_PAK_CACHE_HOT_MAX_BLOCK
                && g_pak_cache_hot_bytes + q->size <= W64_PAK_CACHE_HOT_LIMIT) {
                q->pinned_hot = 1;
                g_pak_cache_hot_bytes += q->size;
                g_pak_cache_hot_admissions++;
            }
            pthread_mutex_unlock(&g_pak_cache_mu);
            pak_cache_free_detached(garbage);
            free(e->data); free(e);
            return;
        }
    }
    /* Pin only small, repeatedly-read blocks. A full hot tier does not
     * evict existing hot entries; the new block falls back to the LRU tier. */
    if (pin_hot && size <= W64_PAK_CACHE_HOT_MAX_BLOCK
        && g_pak_cache_hot_bytes + size <= W64_PAK_CACHE_HOT_LIMIT) {
        e->pinned_hot = 1;
    }
    /* Evict ordinary LRU entries only. If pinned entries alone prevent fitting
     * this request, skip admission instead of breaking the hot-tier guarantee. */
    while (g_pak_cache_bytes + size > W64_PAK_CACHE_LIMIT) {
        pak_cache_entry_t *old = g_pak_cache_tail;
        while (old && old->pinned_hot) old = old->prev;
        if (!old) {
            pthread_mutex_unlock(&g_pak_cache_mu);
            pak_cache_free_detached(garbage);
            free(e->data); free(e);
            return;
        }
        pak_cache_remove(old);
        g_pak_cache_bytes -= old->size;
        g_pak_cache_evictions++;
        g_pak_cache_evicted_bytes += old->size;
        old->prev = garbage;
        garbage = old;
    }
    pak_cache_front(e);
    pak_cache_hash_insert(e);
    g_pak_cache_bytes += size;
    if (e->pinned_hot) {
        g_pak_cache_hot_bytes += size;
        g_pak_cache_hot_admissions++;
    } else {
        g_pak_cache_probationary_admissions++;
    }
    g_pak_cache_stores++;
    g_pak_cache_stored_bytes += size;
    const uint64_t pak_resident = g_pak_cache_bytes;
    pthread_mutex_unlock(&g_pak_cache_mu);
    pak_cache_free_detached(garbage);

    /* PAK and immutable textures share one CPU-cache budget. Trim texture
     * entries after releasing the PAK mutex; COM Release may enter DXVK. */
    if (hp_texture_cache_trim_to) {
        const uint64_t texture_budget = pak_resident < W64_UNIFIED_CACHE_BUDGET
            ? W64_UNIFIED_CACHE_BUDGET - pak_resident : 0;
        hp_texture_cache_trim_to(texture_budget);
    }
}

static void *async_read_worker(void *unused)
{
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&g_async_read_mu);
        /* Demand workers never dequeue speculative cache-warm requests. */
        while (!g_async_read_head || g_async_read_head->prefetch_only)
            pthread_cond_wait(&g_async_read_cv, &g_async_read_mu);
        async_read_req_t *r = g_async_read_head;
        g_async_read_head = r->next;
        if (!g_async_read_head) g_async_read_tail = NULL;
        if (g_async_read_queued) g_async_read_queued--;
        g_async_read_active++;
        pthread_cond_broadcast(&g_async_read_cv);
        pthread_mutex_unlock(&g_async_read_mu);

        ssize_t n;
        int cache_result = pak_cache_read(r->fd, r->offset, r->buffer, r->size);
        if (cache_result == 1) {
            n = r->size;
        } else {
            do { n = pread(r->fd, r->buffer, r->size, r->offset); }
            while (n < 0 && errno == EINTR);
            if (n == (ssize_t)r->size) {
                if (cache_result == 2 && r->size <= W64_PAK_CACHE_PROBATION_MAX_BLOCK)
                    pak_cache_store(r->fd, r->offset, r->buffer, r->size, 0);
                else if (cache_result == 3)
                    pak_cache_store(r->fd, r->offset, r->buffer, r->size, 1);
            }
        }
        /* Publish OVERLAPPED completion under the same mutex used by the
         * event-less GetOverlappedResult predicate; this avoids a data race
         * and prevents a lost condition-variable wakeup. */
        pthread_mutex_lock(&g_async_read_mu);
        if (g_async_read_active) g_async_read_active--;
        if (n < 0) {
            wr64(r->overlapped, 0xC0000001u); /* STATUS_UNSUCCESSFUL */
            wr64(r->overlapped + 8, 0);
        } else if (n == 0 && r->size) {
            wr64(r->overlapped, 0xC0000011u); /* STATUS_END_OF_FILE */
            wr64(r->overlapped + 8, 0);
        } else {
            wr64(r->overlapped, 0);
            wr64(r->overlapped + 8, (uint64_t)n);
        }
        pthread_cond_broadcast(&g_async_read_cv);
        pthread_mutex_unlock(&g_async_read_mu);
        if (r->event) w64_event_set_handle(r->event);
        close(r->fd);
        free(r);
    }
    return NULL;
}

/* One isolated low-priority worker handles cache hints. Since demand requests
 * are inserted before prefetch requests, it only warms cache while the demand
 * queue is empty. It can never consume a demand worker or delay its dequeue. */
static void *async_prefetch_worker(void *unused)
{
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&g_async_read_mu);
        while (g_async_read_active || g_async_read_prefetch_active || !g_async_read_head || !g_async_read_head->prefetch_only)
            pthread_cond_wait(&g_async_read_cv, &g_async_read_mu);
        async_read_req_t *r = g_async_read_head;
        g_async_read_head = r->next;
        if (!g_async_read_head) g_async_read_tail = NULL;
        if (g_async_read_queued) g_async_read_queued--;
        if (g_async_read_prefetch_queued) g_async_read_prefetch_queued--;
        g_async_read_prefetch_active++;
        pthread_cond_broadcast(&g_async_read_cv);
        pthread_mutex_unlock(&g_async_read_mu);

        int rc = readahead(r->fd, r->offset, r->size);
        if (rc != 0)
            (void)posix_fadvise(r->fd, r->offset, (off_t)r->size, POSIX_FADV_WILLNEED);
        unsigned completed = __atomic_add_fetch(&g_async_prefetch_completed, 1u, __ATOMIC_RELAXED);
        if (completed == 1u || (completed % 512u) == 0u)
            w64_log("[pak-prefetch] completed=%u offset=%lld bytes=%u readahead=%s",
                completed, (long long)r->offset, r->size, rc == 0 ? "ok" : "fadvise-fallback");
        pthread_mutex_lock(&g_async_read_mu);
        if (g_async_read_prefetch_active) g_async_read_prefetch_active--;
        pthread_cond_broadcast(&g_async_read_cv);
        pthread_mutex_unlock(&g_async_read_mu);
        close(r->fd);
        free(r);
    }
    return NULL;
}

static void async_read_init(void)
{
    unsigned started = 0;
    for (unsigned i = 0; i < W64_ASYNC_READ_WORKERS; i++) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, async_read_worker, NULL) != 0)
            break;
        pthread_detach(thread);
        started++;
    }
    g_async_read_ready = started != 0;
    if (g_async_read_ready) {
        pthread_t prefetch_thread;
        if (pthread_create(&prefetch_thread, NULL, async_prefetch_worker, NULL) == 0) {
            pthread_detach(prefetch_thread);
            g_async_prefetch_ready = 1;
        }
    }
}

static int async_read_submit(int fd, void *buffer, uint32_t size, off_t offset,
                             uint64_t overlapped, uint64_t event)
{
    if (pthread_once(&g_async_read_once, async_read_init) != 0 || !g_async_read_ready)
        return 0;
    async_read_req_t *r = calloc(1, sizeof *r);
    if (!r) return 0;
    r->fd = dup(fd);
    if (r->fd < 0) { free(r); return 0; }
    r->buffer = buffer;
    r->size = size;
    r->offset = offset;
    r->overlapped = overlapped;
    r->event = event;

    pthread_mutex_lock(&g_async_read_mu);
    if (g_async_read_queued >= W64_ASYNC_READ_QUEUE_LIMIT) {
        pthread_mutex_unlock(&g_async_read_mu);
        close(r->fd);
        free(r);
        return 0;
    }
    /* Demand reads stay ahead of speculative cache warming. Preserve FIFO
     * order among demand reads and insert before the first queued prefetch. */
    async_read_req_t *prev = NULL, *cur = g_async_read_head;
    while (cur && !cur->prefetch_only) { prev = cur; cur = cur->next; }
    r->next = cur;
    if (prev) prev->next = r; else g_async_read_head = r;
    if (!cur) g_async_read_tail = r;
    if (!g_async_read_tail) g_async_read_tail = r;
    g_async_read_queued++;
    pthread_cond_broadcast(&g_async_read_cv);
    pthread_mutex_unlock(&g_async_read_mu);
    return 1;
}

static int async_prefetch_submit(int fd, off_t offset, size_t size)
{
    if (pthread_once(&g_async_read_once, async_read_init) != 0 || !g_async_read_ready || !g_async_prefetch_ready)
        return 0;
    async_read_req_t *r = calloc(1, sizeof *r);
    if (!r) return 0;
    r->fd = dup(fd);
    if (r->fd < 0) { free(r); return 0; }
    struct stat st;
    if (offset < 0 || fstat(fd, &st) != 0 || offset >= st.st_size) { close(r->fd); free(r); return 0; }
    size_t available = (size_t)((uint64_t)st.st_size - (uint64_t)offset);
    if (size > (256u << 10)) size = (256u << 10);
    if (size > available) size = available;
    if (!size) { close(r->fd); free(r); return 0; }
    r->offset = offset;
    r->size = (uint32_t)size;
    r->prefetch_only = 1;
    r->prefetch_dev = st.st_dev;
    r->prefetch_ino = st.st_ino;
    pthread_mutex_lock(&g_async_read_mu);
    /* Do not enqueue duplicate or overlapping cache-warm requests for this PAK. */
    off_t end = offset + (off_t)size;
    for (async_read_req_t *q = g_async_read_head; q; q = q->next) {
        if (q->prefetch_only && q->prefetch_dev == st.st_dev && q->prefetch_ino == st.st_ino) {
            off_t qend = q->offset + (off_t)q->size;
            if (offset < qend && q->offset < end) {
                pthread_mutex_unlock(&g_async_read_mu);
                close(r->fd); free(r); return 0;
            }
        }
    }
    if (g_async_read_queued >= W64_ASYNC_READ_QUEUE_LIMIT
        || g_async_read_prefetch_queued + g_async_read_prefetch_active >= W64_ASYNC_PREFETCH_QUEUE_LIMIT) {
        pthread_mutex_unlock(&g_async_read_mu);
        close(r->fd);
        free(r);
        return 0;
    }
    if (g_async_read_tail) g_async_read_tail->next = r;
    else g_async_read_head = r;
    g_async_read_tail = r;
    g_async_read_queued++;
    g_async_read_prefetch_queued++;
    pthread_cond_broadcast(&g_async_read_cv);
    pthread_mutex_unlock(&g_async_read_mu);
    return 1;
}

static uint64_t ft_from_ts(struct timespec ts) { return 116444736000000000ull + (uint64_t)ts.tv_sec * 10000000ull + (uint64_t)ts.tv_nsec / 100; }

static uint32_t attrs_of(const struct stat *st, const char *name)
{
    uint32_t a = S_ISDIR(st->st_mode) ? 0x10 : 0x80;         /* DIRECTORY : NORMAL */
    if (name) { const char *b = strrchr(name, '/'); b = b ? b + 1 : name; if (b[0] == '.' && b[1] && b[1] != '.') a |= 2; }
    return a;
}

/* Memory-saving defaults for phones and tablets (W64_LOWMEM, on by default on Android): the game
 * keeps ~4.7 GB on the heap at full quality, above what Android lets a foreground app hold.
 * Its own settings texture_scale_* (bitmap resolution) and curve_resolution (vector tessellation)
 * bring that down; missing keys are added to settings.txt before the game reads it. */
static int lowmem(void)
{
    const char *e = getenv("W64_LOWMEM");
#ifdef __ANDROID__
    return !e || atoi(e) != 0;
#else
    return e && atoi(e) != 0;
#endif
}
static void settings_defaults(const char *path)
{
    /* values forced on every start; none of them is in the game's settings menu */
    static const char *keys[][2] = {
        { "texture_scale_big", "0.5" }, { "curve_resolution", "2.5" }, { "soundeffect_cache_size_mb", "64" },
        { "antialias", "0" }, { NULL, NULL }
    };
    static char buf[65536], out[66000];
    FILE *f = fopen(path, "rb");
    size_t n = 0, o = 0;
    if (f) { n = fread(buf, 1, sizeof buf - 1, f); fclose(f); }
    buf[n] = 0;
    int done[8] = { 0 }, changed = 0;
    const char *eol = strstr(buf, "\r\n") ? "\r\n" : "\n";
    for (char *line = buf; *line; ) {
        char *e = strchr(line, '\n');
        size_t len = e ? (size_t)(e - line + 1) : strlen(line);
        int k;
        for (k = 0; keys[k][0]; k++) {
            size_t kl = strlen(keys[k][0]);
            if (!strncmp(line, keys[k][0], kl) && line[kl] == ' ') break;
        }
        if (keys[k][0]) {
            char want[128];
            snprintf(want, sizeof want, "%s %s%s", keys[k][0], keys[k][1], eol);
            if (strncmp(line, want, len) || strlen(want) != len) changed = 1;
            o += (size_t)snprintf(out + o, sizeof out - o, "%s", want);
            done[k] = 1;
        } else if (o + len < sizeof out) { memcpy(out + o, line, len); o += len; }
        line += len;
    }
    if (o && out[o - 1] != '\n') o += (size_t)snprintf(out + o, sizeof out - o, "%s", eol);
    for (int k = 0; keys[k][0]; k++)
        if (!done[k]) { o += (size_t)snprintf(out + o, sizeof out - o, "%s %s%s", keys[k][0], keys[k][1], eol); changed = 1; }
    if (!changed) return;
    mkdirs_for(path);
    f = fopen(path, "wb");
    if (!f) return;
    fwrite(out, 1, o, f);
    fclose(f);
    w64_log("[lowmem] %s: texture_scale_big 0.5, curve_resolution 2.5, soundeffect_cache 64 MB, antialias 0", path);
}

static uint64_t open_file(const char *path, uint32_t access, uint32_t disp, uint32_t flags)
{
    size_t pl = strlen(path);
    (void)pl; (void)access;
    if (!strcasecmp(path + (strlen(path) > 4 ? strlen(path) - 4 : 0), "/nul") ) {
        int fd = open("/dev/null", O_RDWR);
        fobj_t *o = calloc(1, sizeof *o); o->fd = fd;
        pthread_mutex_init(&o->read_mu, NULL);
        return w64_handle_new(H_FILE, o);
    }
    struct stat st;
    int exists = stat(path, &st) == 0;
    if (exists && S_ISDIR(st.st_mode)) {
        if (!(flags & 0x02000000)) { w64_set_last_error(ERROR_ACCESS_DENIED); return INVALID_HANDLE; }   /* BACKUP_SEMANTICS */
        int fd = open(path, O_RDONLY | O_DIRECTORY);
        if (fd < 0) { w64_set_last_error(errno_to_win(errno)); return INVALID_HANDLE; }
        fobj_t *o = calloc(1, sizeof *o); o->fd = fd; o->is_dir = 1; snprintf(o->path, sizeof o->path, "%s", path);
        pthread_mutex_init(&o->read_mu, NULL);
        return w64_handle_new(H_FILE, o);
    }
    int wr = (access & 0x40000000) || (access & 0x10000000) || (access & 0x2) || (access & 0x4);
    int rd = (access & 0x80000000) || (access & 0x10000000) || (access & 0x1) || !wr;
    char ov_buf[1400];
    if (wr && w64_userdir[0] && w64_gamedir[0]) {
        size_t gl = strlen(w64_gamedir);
        if (!strncmp(path, w64_gamedir, gl) && path[gl] == '/') {
            snprintf(ov_buf, sizeof ov_buf, "%s/game_overlay%s", w64_userdir, path + gl);
            mkdirs_for(ov_buf);
            /* Copy-on-write if opening an existing read-only game file for in-place modification */
            struct stat ovst;
            if (exists && stat(ov_buf, &ovst) != 0 && disp != 2 && disp != 5) {
                FILE *src = fopen(path, "rb");
                FILE *dst = src ? fopen(ov_buf, "wb") : NULL;
                if (src && dst) {
                    char cbuf[8192]; size_t cn;
                    while ((cn = fread(cbuf, 1, sizeof cbuf, src)) > 0) fwrite(cbuf, 1, cn, dst);
                }
                if (dst) fclose(dst);
                if (src) fclose(src);
            }
            path = ov_buf;
            exists = stat(path, &st) == 0;
        }
    }
    int of = (rd && wr) ? O_RDWR : wr ? O_WRONLY : O_RDONLY;
    switch (disp) {
    case 1: if (exists) { w64_set_last_error(ERROR_FILE_EXISTS); return INVALID_HANDLE; } of |= O_CREAT | O_EXCL; break;
    case 2: of |= O_CREAT | O_TRUNC; break;
    case 3: if (!exists) { w64_set_last_error(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE; } break;
    case 4: of |= O_CREAT; break;
    case 5: if (!exists) { w64_set_last_error(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE; } of |= O_TRUNC; break;
    }
    if (of & O_CREAT) mkdirs_for(path);
    int fd = open(path, of | O_CLOEXEC, 0666);
    if (fd < 0 && (of & O_ACCMODE) == O_RDWR && errno == EACCES) fd = open(path, (of & ~O_ACCMODE) | O_RDONLY | O_CLOEXEC, 0666);
    if (fd < 0) { w64_set_last_error(errno_to_win(errno)); return INVALID_HANDLE; }
    fobj_t *o = calloc(1, sizeof *o); o->fd = fd; snprintf(o->path, sizeof o->path, "%s", path);
    pthread_mutex_init(&o->read_mu, NULL);
    w64_set_last_error(exists && (disp == 2 || disp == 4) ? ERROR_ALREADY_EXISTS : 0);
    if (w64_trace) w64_log("[file] open %s -> fd %d", path, fd);
    return w64_handle_new(H_FILE, o);
}

static void CreateFileW_(CPU *c)
{
    char *u = w16_to_utf8(AW(0), -1);
    char p[1024];
    if (!strcmp(u, "CONOUT$")) { free(u); RET(STD_OUT); }
    if (!strcmp(u, "CONIN$")) { free(u); RET(STD_IN); }
    w64_host_path(u, p, sizeof p);
    uint64_t h = open_file(p, AU(1), AU(4), AU(5));
    static int ftrace = -1;
    if (ftrace < 0) ftrace = getenv("W64_FILES") != NULL;
    if (ftrace) w64_log("[file] CreateFileW %s acc %#x disp %u -> %#llx", u, AU(1), AU(4), (unsigned long long)h);
    else if (h == INVALID_HANDLE && w64_trace) w64_log("[file] CreateFileW %s (%s) failed %u", u, p, w64_get_last_error());
    free(u);
    RET(h);
}
static void CreateFileA_(CPU *c)
{
    char p[1024];
    w64_host_path(AS(0), p, sizeof p);
    RET(open_file(p, AU(1), AU(4), AU(5)));
}

static void ReadFile_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    if (!o) { w64_set_last_error(ERROR_INVALID_HANDLE); RET(0); }
    uint64_t ov = A(4), event = ov ? rd64(ov + 24) : 0;
    off_t off = ov ? (off_t)(rd32(ov + 16) | ((uint64_t)rd32(ov + 20) << 32)) : -1;
    uint32_t requested = AU(2);
    size_t read_path_len = strlen(o->path);
    int pak_file = read_path_len >= 4 && !strcasecmp(o->path + read_path_len - 4, ".pak");
    static unsigned io_trace_count;
    static unsigned slow_io_trace_count;
    static int full_io_trace = -1;
    if (full_io_trace < 0) {
        const char *e = getenv("W64_IO_TRACE");
        full_io_trace = e && *e && atoi(e) != 0;
    }
    unsigned trace_id = __atomic_fetch_add(&io_trace_count, 1, __ATOMIC_RELAXED);
    uint64_t caller = c->rsp ? rd64(c->rsp) : 0;
    struct timespec ts0, ts1;
    /* Slow-read sampling only needs millisecond precision. Use the kernel's
     * coarse monotonic clock on the hot path; retain precise timing for an
     * explicitly requested full I/O trace. */
    clockid_t io_clock = CLOCK_MONOTONIC;
#ifdef CLOCK_MONOTONIC_COARSE
    if (!full_io_trace) io_clock = CLOCK_MONOTONIC_COARSE;
#endif
    clock_gettime(io_clock, &ts0);
    /* Keep a bounded prefix by default. Full slow-read tracing is opt-in because
     * w64_log flushes synchronously and the game can issue thousands of asset reads. */
    /* Logging is synchronous and can serialize guest I/O workers. Keep it opt-in;
     * the slow-read sampler below remains available for targeted diagnostics. */
    int trace = full_io_trace && trace_id < 160;
    if (trace)
        w64_log("[io-read] begin id=%u tid=%llx fd=%d path=%s off=%lld size=%u overlapped=%d event=%#llx caller=%#llx",
                trace_id, (unsigned long long)w64_thread_id(), o->fd, o->path,
                (long long)off, requested, ov != 0, (unsigned long long)event,
                (unsigned long long)caller);
    ssize_t n;
    int prefetch_pending = 0;
    off_t prefetch_offset = 0;
    size_t prefetch_size = 0;
    if (ov && off >= 0 && requested >= (32u << 10)) {
        int package_file = pak_file;
        int storage_fuse_path = !strncmp(o->path, "/storage/", 9);
        if (package_file) {
            uint64_t tid = w64_thread_id();
            off_t previous_end = __atomic_load_n(&o->last_read_end, __ATOMIC_RELAXED);
            uint64_t previous_tid = __atomic_load_n(&o->last_read_tid, __ATOMIC_RELAXED);
            /* Predict only after contiguous ranges from the same guest thread.
             * On shared /storage (FUSE), issue a much smaller 64 KiB hint and
             * throttle it to one per MiB of forward progress. The isolated
             * low-priority worker runs only when demand I/O is idle, so this
             * never occupies either demand worker or blocks the game thread. */
            const uint32_t min_sequence = storage_fuse_path ? (64u << 10) : (128u << 10);
            if (previous_tid == tid && previous_end == off && requested >= min_sequence) {
                prefetch_offset = off + (off_t)requested;
                const size_t max_hint = storage_fuse_path ? (64u << 10) : (256u << 10);
                prefetch_size = requested > max_hint ? max_hint : requested;
                off_t last_prefetch = __atomic_load_n(&o->last_prefetch_end, __ATOMIC_RELAXED);
                const off_t min_progress = storage_fuse_path ? (1u << 20) : (512u << 10);
                if (!storage_fuse_path || !last_prefetch
                    || prefetch_offset >= last_prefetch + min_progress)
                    prefetch_pending = 1;
            }
            __atomic_store_n(&o->last_read_end, off + (off_t)requested, __ATOMIC_RELAXED);
            __atomic_store_n(&o->last_read_tid, tid, __ATOMIC_RELAXED);
        }
    }
    if (ov && event && off >= 0 && requested >= (64u << 10)) {
        size_t path_len = strlen(o->path);
        int package_file = path_len >= 4
            && !strcasecmp(o->path + path_len - 4, ".pak");
        if (package_file) {
            /* Only event-backed OVERLAPPED requests are safe to detach from
             * the guest thread in this compatibility layer. Some RE Engine
             * callers omit hEvent and rely on file-handle completion state;
             * returning IO_PENDING without emulating that state can let the
             * guest reuse its OVERLAPPED/buffer before the worker finishes. */
            w64_event_reset_handle(event);
            wr64(ov, 0x103u);
            wr64(ov + 8, 0);
            if (async_read_submit(o->fd, AP(1), requested, off, ov, event)) {
                /* Demand is now visible to its workers before cache warming. */
                if (prefetch_pending && async_prefetch_submit(o->fd, prefetch_offset, prefetch_size))
                    __atomic_store_n(&o->last_prefetch_end, prefetch_offset + (off_t)prefetch_size, __ATOMIC_RELAXED);
                if (A(3)) wr32(A(3), 0);
                w64_set_last_error(ERROR_IO_PENDING);
                RET(0);
            }
        }
    }
    /* The speculative prefetch worker is intentionally separate from demand
     * workers. Shared-storage hints are capped at 64 KiB and admitted only after
     * sequential reads; synchronous /storage demand reads still avoid the
     * global async-I/O mutex. */
    int pak_cacheable = pak_file && off >= 0
        && requested >= W64_PAK_CACHE_MIN_BLOCK
        && requested <= W64_PAK_CACHE_MAX_BLOCK;
    int sync_pak_demand = pak_file && off >= 0;
    if (ov) {
        /* Complete pread synchronously, but preserve Win32 OVERLAPPED
         * completion semantics for callers that wait on hEvent. */
        if (event) w64_event_reset_handle(event);
        wr64(ov, 0x103u); /* STATUS_PENDING while the host operation runs */
        wr64(ov + 8, 0);
        if (sync_pak_demand) {
            pthread_mutex_lock(&g_async_read_mu);
            g_async_read_active++;
            pthread_cond_broadcast(&g_async_read_cv);
            pthread_mutex_unlock(&g_async_read_mu);
        }
        int cache_result = pak_cacheable ? pak_cache_read(o->fd, off, AP(1), requested) : 0;
        if (cache_result == 1) {
            n = requested;
        } else {
            n = pread(o->fd, AP(1), requested, off);
            if (n == (ssize_t)requested) {
                if (cache_result == 2 && requested <= W64_PAK_CACHE_PROBATION_MAX_BLOCK)
                    pak_cache_store(o->fd, off, AP(1), requested, 0);
                else if (cache_result == 3)
                    pak_cache_store(o->fd, off, AP(1), requested, 1);
            }
        }
        if (sync_pak_demand) {
            pthread_mutex_lock(&g_async_read_mu);
            if (g_async_read_active) g_async_read_active--;
            pthread_cond_broadcast(&g_async_read_cv);
            pthread_mutex_unlock(&g_async_read_mu);
        }
        if (n >= 0) { wr64(ov, 0); wr64(ov + 8, (uint64_t)n); }
        else { wr64(ov, 0xC0000001u); wr64(ov + 8, 0); }
    } else if (pak_file) {
        /* Count synchronous PAK demand so the speculative readahead worker
         * never runs concurrently with a foreground package read. */
        pthread_mutex_lock(&g_async_read_mu);
        g_async_read_active++;
        pthread_cond_broadcast(&g_async_read_cv);
        pthread_mutex_unlock(&g_async_read_mu);
        /* Serialize every non-OVERLAPPED PAK read on this handle so the
         * pread+lseek cache path cannot race a smaller read on the same fd. */
        pthread_mutex_lock(&o->read_mu);
        if (requested >= W64_PAK_CACHE_MIN_BLOCK
            && requested <= W64_PAK_CACHE_MAX_BLOCK) {
            off_t sync_off = lseek(o->fd, 0, SEEK_CUR);
            if (sync_off >= 0) {
                int cache_result = pak_cache_read(o->fd, sync_off, AP(1), requested);
                if (cache_result == 1) {
                    n = requested;
                } else {
                    do { n = pread(o->fd, AP(1), requested, sync_off); }
                    while (n < 0 && errno == EINTR);
                    if (n == (ssize_t)requested) {
                        if (cache_result == 2 && requested <= W64_PAK_CACHE_PROBATION_MAX_BLOCK)
                            pak_cache_store(o->fd, sync_off, AP(1), requested, 0);
                        else if (cache_result == 3)
                            pak_cache_store(o->fd, sync_off, AP(1), requested, 1);
                    }
                }
                if (n > 0) (void)lseek(o->fd, sync_off + n, SEEK_SET);
            } else {
                do { n = read(o->fd, AP(1), requested); }
                while (n < 0 && errno == EINTR);
            }
        } else {
            do { n = read(o->fd, AP(1), requested); }
            while (n < 0 && errno == EINTR);
        }
        pthread_mutex_unlock(&o->read_mu);
        pthread_mutex_lock(&g_async_read_mu);
        if (g_async_read_active) g_async_read_active--;
        pthread_cond_broadcast(&g_async_read_cv);
        pthread_mutex_unlock(&g_async_read_mu);
    } else {
        n = read(o->fd, AP(1), requested);
    }
    if (n >= 0 && prefetch_pending && async_prefetch_submit(o->fd, prefetch_offset, prefetch_size))
        __atomic_store_n(&o->last_prefetch_end, prefetch_offset + (off_t)prefetch_size, __ATOMIC_RELAXED);
    clock_gettime(io_clock, &ts1);
    /* Normalize the nanosecond borrow before converting to unsigned. Casting a
     * negative tv_nsec delta to uint64_t first wraps to ~2^64 and corrupts logs. */
    int64_t elapsed_sec = (int64_t)ts1.tv_sec - (int64_t)ts0.tv_sec;
    int64_t elapsed_nsec = (int64_t)ts1.tv_nsec - (int64_t)ts0.tv_nsec;
    if (elapsed_nsec < 0) { elapsed_sec--; elapsed_nsec += 1000000000ll; }
    uint64_t elapsed_us = elapsed_sec >= 0
        ? (uint64_t)elapsed_sec * 1000000ull + (uint64_t)elapsed_nsec / 1000ull
        : 0;
    int slow_trace = 0;
    /* A 60 FPS frame is only 16.7 ms. Capture occasional PAK reads above 4 ms,
     * not just catastrophic 100 ms stalls; keep logging bounded because the
     * logger flushes synchronously on Android. */
    if (elapsed_us >= 4000ull) {
        unsigned slow_id = __atomic_fetch_add(&slow_io_trace_count, 1, __ATOMIC_RELAXED);
        slow_trace = full_io_trace || slow_id < 32 || (slow_id % 256u) == 0;
    }
    if (trace || slow_trace)
        w64_log("[io-read] end id=%u tid=%llx result=%lld errno=%d elapsed=%lluus path=%s off=%lld size=%u overlapped=%d event=%#llx%s",
                trace_id, (unsigned long long)w64_thread_id(), (long long)n,
                n < 0 ? errno : 0, (unsigned long long)elapsed_us, o->path,
                (long long)off, requested, ov != 0, (unsigned long long)event,
                slow_trace && !full_io_trace && trace_id >= 160 ? " sampled" : "");
    if (n < 0) {
        if (event) w64_event_set_handle(event);
        w64_set_last_error(errno_to_win(errno));
        if (A(3)) wr32(A(3), 0);
        RET(0);
    }
    if (ov && n == 0 && requested) {
        wr64(ov, 0xC0000011u); /* STATUS_END_OF_FILE */
        if (event) w64_event_set_handle(event);
        w64_set_last_error(38 /* ERROR_HANDLE_EOF */);
        if (A(3)) wr32(A(3), 0);
        RET(0);
    }
    if (event) w64_event_set_handle(event);
    if (A(3)) wr32(A(3), (uint32_t)n);
    RET(1);
}
/* W64_LOGTRAP="text": when the game writes a line containing it (its log file), the guest call
 * stack goes to the runtime log - the first few times. */
static void logtrap(CPU *c, const void *buf, size_t n)
{
    static const char *trap = (const char *)1;
    static int hits;
    if (trap == (const char *)1) trap = getenv("W64_LOGTRAP");
    if (!trap || hits >= 4 || n == 0) return;
    char b[512]; size_t k = n < sizeof b - 1 ? n : sizeof b - 1;
    memcpy(b, buf, k); b[k] = 0;
    if (!strstr(b, trap)) return;
    hits++;
    w64_log("[logtrap] %s", b);
    /* deeper than w64_backtrace: the C# caller sits under Unity's logging and marshalling frames */
    int k2 = 0;
    for (uint64_t p = c->rsp; k2 < 64 && p < c->rsp + 0x40000; p += 8) {
        uint64_t v = rd64(p);
        w64_module_t *m = w64_module_by_va(v);
        if (m && v > m->base + 0x1000) { w64_log("[logtrap]   +%#llx %#llx", (unsigned long long)(p - c->rsp), (unsigned long long)v); k2++; }
    }
}
static void WriteFile_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    if (!o) { w64_set_last_error(ERROR_INVALID_HANDLE); RET(0); }
    logtrap(c, AP(1), AU(2));
    uint64_t ov = A(4), event = ov ? rd64(ov + 24) : 0;
    ssize_t n;
    if (event) w64_event_reset_handle(event);
    if (ov) { wr64(ov, 0x103u); wr64(ov + 8, 0); }
    if (o->std) {
        if (o->fd == 1 || o->fd == 2) { char b[4096]; size_t k = AU(2) < sizeof b - 1 ? AU(2) : sizeof b - 1; memcpy(b, AP(1), k); b[k] = 0; w64_log("[guest] %s", b); }
        n = AU(2);
    } else if (ov) {
        off_t off = (off_t)(rd32(ov + 16) | ((uint64_t)rd32(ov + 20) << 32));
        n = pwrite(o->fd, AP(1), AU(2), off);
    } else {
        n = write(o->fd, AP(1), AU(2));
    }
    if (n < 0) {
        if (ov) wr64(ov, 0xC0000001u);
        if (event) w64_event_set_handle(event);
        w64_set_last_error(errno_to_win(errno));
        if (A(3)) wr32(A(3), 0);
        RET(0);
    }
    if (ov) { wr64(ov, 0); wr64(ov + 8, (uint64_t)n); }
    if (event) w64_event_set_handle(event);
    if (A(3)) wr32(A(3), (uint32_t)n);
    RET(1);
}
static void SetFilePointer_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    if (!o) RET(0xFFFFFFFFu);
    int64_t d = AI(1);
    if (A(2)) d = (int64_t)(((uint64_t)rd32(A(2)) << 32) | AU(1));
    int pak_locked = o->path[0] && strlen(o->path) >= 4
        && !strcasecmp(o->path + strlen(o->path) - 4, ".pak");
    if (pak_locked) pthread_mutex_lock(&o->read_mu);
    off_t r = lseek(o->fd, d, AU(3) == 0 ? SEEK_SET : AU(3) == 1 ? SEEK_CUR : SEEK_END);
    if (pak_locked) pthread_mutex_unlock(&o->read_mu);
    if (r < 0) { w64_set_last_error(131); RET(0xFFFFFFFFu); }
    if (A(2)) wr32(A(2), (uint32_t)((uint64_t)r >> 32));
    w64_set_last_error(0);
    RET((uint32_t)r);
}
static void SetFilePointerEx_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    if (!o) RET(0);
    int pak_locked = o->path[0] && strlen(o->path) >= 4
        && !strcasecmp(o->path + strlen(o->path) - 4, ".pak");
    if (pak_locked) pthread_mutex_lock(&o->read_mu);
    off_t r = lseek(o->fd, (off_t)(int64_t)A(1), AU(3) == 0 ? SEEK_SET : AU(3) == 1 ? SEEK_CUR : SEEK_END);
    if (pak_locked) pthread_mutex_unlock(&o->read_mu);
    if (r < 0) { w64_set_last_error(131); RET(0); }
    if (A(2)) wr64(A(2), (uint64_t)r);
    RET(1);
}
static void GetFileSize_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    struct stat st;
    if (!o || fstat(o->fd, &st)) RET(0xFFFFFFFFu);
    if (A(1)) wr32(A(1), (uint32_t)((uint64_t)st.st_size >> 32));
    RET((uint32_t)st.st_size);
}
static void GetFileSizeEx_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    struct stat st;
    if (!o || fstat(o->fd, &st)) RET(0);
    wr64(A(1), (uint64_t)st.st_size);
    RET(1);
}
static void GetFileType_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    if (!o) RET(0);
    RET(o->std ? 2 /* CHAR */ : 1 /* DISK */);
}
static void SetEndOfFile_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    if (!o) RET(0);
    off_t p = lseek(o->fd, 0, SEEK_CUR);
    RET(ftruncate(o->fd, p) == 0);
}
static void FlushFileBuffers_(CPU *c) { fobj_t *o = fobj(A(0)); if (o && !o->std) fsync(o->fd); RET(1); }
static void GetFileTime_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    struct stat st;
    if (!o || fstat(o->fd, &st)) RET(0);
    if (A(1)) wr64(A(1), ft_from_ts(st.st_ctim));
    if (A(2)) wr64(A(2), ft_from_ts(st.st_atim));
    if (A(3)) wr64(A(3), ft_from_ts(st.st_mtim));
    RET(1);
}
static void GetFileInformationByHandleEx_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    struct stat st;
    if (!o || fstat(o->fd, &st)) { w64_set_last_error(ERROR_INVALID_HANDLE); RET(0); }
    uint32_t cls = AU(1);
    uint8_t *b = AP(2);
    uint32_t n = AU(3);
    memset(b, 0, n);
    if (cls == 0 && n >= 40) {           /* FileBasicInfo */
        uint64_t t;
        t = ft_from_ts(st.st_ctim); memcpy(b, &t, 8);
        t = ft_from_ts(st.st_atim); memcpy(b + 8, &t, 8);
        t = ft_from_ts(st.st_mtim); memcpy(b + 16, &t, 8); memcpy(b + 24, &t, 8);
        uint32_t a = attrs_of(&st, o->path); memcpy(b + 32, &a, 4);
        RET(1);
    }
    if (cls == 1 && n >= 24) {           /* FileStandardInfo */
        uint64_t sz = (uint64_t)st.st_size, al = (sz + 4095) & ~4095ull;
        uint32_t links = (uint32_t)st.st_nlink;
        memcpy(b, &al, 8); memcpy(b + 8, &sz, 8); memcpy(b + 16, &links, 4);
        b[21] = S_ISDIR(st.st_mode);
        RET(1);
    }
    if (cls == 9 && n >= 8) {            /* FileAttributeTagInfo */
        uint32_t a = attrs_of(&st, o->path); memcpy(b, &a, 4);
        RET(1);
    }
    if (cls == 18 && n >= 24) {          /* FileIdInfo */
        uint64_t vs = (uint64_t)st.st_dev, id = (uint64_t)st.st_ino;
        memcpy(b, &vs, 8); memcpy(b + 8, &id, 8);
        RET(1);
    }
    w64_set_last_error(87);
    RET(0);
}
static void SetFileInformationByHandle_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    if (!o) RET(0);
    uint32_t cls = AU(1);
    uint8_t *b = AP(2);
    if (cls == 4 || cls == 21) {         /* FileDispositionInfo(Ex): delete */
        if (b[0] & 1) { if (o->is_dir) rmdir(o->path); else unlink(o->path); }
        RET(1);
    }
    if (cls == 3 || cls == 22) {         /* FileRenameInfo(Ex) */
        uint32_t len; memcpy(&len, b + 16, 4);
        char *u = w16_to_utf8((const uint16_t *)(b + 20), (int)(len / 2));
        char np[1024];
        w64_host_path(u, np, sizeof np);
        free(u);
        if (rename(o->path, np)) { w64_set_last_error(errno_to_win(errno)); RET(0); }
        snprintf(o->path, sizeof o->path, "%s", np);
        RET(1);
    }
    RET(1);
}

/* ------------------------------------------------------------------ mappings */
typedef struct { int fd; uint64_t size; uint32_t prot; } mapobj_t;
typedef struct { uintptr_t addr; uint64_t len; } view_t;
static view_t *g_views; static int g_nview, g_capview;
static pthread_mutex_t g_view_mu = PTHREAD_MUTEX_INITIALIZER;
static void CreateFileMappingW_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    mapobj_t *m = calloc(1, sizeof *m);
    m->fd = o ? o->fd : -1;
    m->size = ((uint64_t)AU(3) << 32) | AU(4);
    m->prot = AU(2);
    if (m->fd >= 0 && m->size) {
        struct stat st;
        if (!fstat(m->fd, &st) && (uint64_t)st.st_size < m->size && (m->prot & 0x04)) if (ftruncate(m->fd, (off_t)m->size)) {}
    }
    RET(w64_handle_new(H_MAPPING, m));
}
static void MapViewOfFile_(CPU *c)
{
    mapobj_t *m = w64_handle_get(A(0), H_MAPPING);
    if (!m) RET(0);
    uint64_t off = ((uint64_t)AU(2) << 32) | AU(3), n = A(4);
    if (!n) {
        if (m->fd >= 0) { struct stat st; fstat(m->fd, &st); n = (uint64_t)st.st_size - off; }
        else n = m->size;
    }
    int prot = PROT_READ | ((AU(1) & 2) ? PROT_WRITE : 0);
    void *p = m->fd >= 0 ? mmap(NULL, n, prot, (AU(1) & 1) ? MAP_PRIVATE : MAP_SHARED, m->fd, (off_t)off)
                         : mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) RET(0);
    pthread_mutex_lock(&g_view_mu);
    if (g_nview == g_capview) { g_capview = g_capview ? g_capview * 2 : 64; g_views = realloc(g_views, sizeof *g_views * (size_t)g_capview); }
    g_views[g_nview++] = (view_t){ (uintptr_t)p, n };
    pthread_mutex_unlock(&g_view_mu);
    RET((uintptr_t)p);
}
/* views are unmapped for real: Unity maps and unmaps asset data while it loads */
static void UnmapViewOfFile_(CPU *c)
{
    uintptr_t a = (uintptr_t)A(0);
    pthread_mutex_lock(&g_view_mu);
    for (int i = 0; i < g_nview; i++)
        if (g_views[i].addr == a) { munmap((void *)a, g_views[i].len); g_views[i] = g_views[--g_nview]; break; }
    pthread_mutex_unlock(&g_view_mu);
    RET(1);
}
static void FlushViewOfFile_(CPU *c) { RET(1); }

/* ------------------------------------------------------------------ attributes, dirs */
static int fill_attr_data(const char *p, uint8_t *b)
{
    struct stat st;
    if (stat(p, &st)) return 0;
    uint32_t a = attrs_of(&st, p);
    uint64_t t;
    memcpy(b, &a, 4);
    t = ft_from_ts(st.st_ctim); memcpy(b + 4, &t, 8);
    t = ft_from_ts(st.st_atim); memcpy(b + 12, &t, 8);
    t = ft_from_ts(st.st_mtim); memcpy(b + 20, &t, 8);
    uint32_t hi = (uint32_t)((uint64_t)st.st_size >> 32), lo = (uint32_t)st.st_size;
    if (S_ISDIR(st.st_mode)) hi = lo = 0;
    memcpy(b + 28, &hi, 4); memcpy(b + 32, &lo, 4);
    return 1;
}
static void GetFileAttributesW_(CPU *c)
{
    char p[1024]; struct stat st;
    host_path_w(AW(0), p, sizeof p);
    if (stat(p, &st)) { w64_set_last_error(errno_to_win(errno)); RET(0xFFFFFFFFu); }
    RET(attrs_of(&st, p));
}
static void GetFileAttributesA_(CPU *c)
{
    char p[1024]; struct stat st;
    w64_host_path(AS(0), p, sizeof p);
    if (stat(p, &st)) { w64_set_last_error(errno_to_win(errno)); RET(0xFFFFFFFFu); }
    RET(attrs_of(&st, p));
}
static void GetFileAttributesExW_(CPU *c)
{
    char p[1024];
    host_path_w(AW(0), p, sizeof p);
    if (!fill_attr_data(p, AP(2))) { w64_set_last_error(errno_to_win(errno)); RET(0); }
    RET(1);
}
static void CreateDirectoryW_(CPU *c)
{
    char p[1024];
    host_path_w(AW(0), p, sizeof p);
    struct stat st;
    /* first: on a read-only mount (the game folder on Android) mkdir says EACCES even when it exists */
    if (stat(p, &st) == 0) { w64_set_last_error(ERROR_ALREADY_EXISTS); RET(0); }
    mkdirs_for(p);
    if (mkdir(p, 0777)) { w64_set_last_error(errno == EEXIST ? ERROR_ALREADY_EXISTS : errno_to_win(errno)); RET(0); }
    RET(1);
}
static void RemoveDirectoryW_(CPU *c)
{
    char p[1024];
    host_path_w(AW(0), p, sizeof p);
    if (rmdir(p)) { w64_set_last_error(errno_to_win(errno)); RET(0); }
    RET(1);
}
static void DeleteFileW_(CPU *c)
{
    char p[1024];
    host_path_w(AW(0), p, sizeof p);
    if (unlink(p)) { w64_set_last_error(errno_to_win(errno)); RET(0); }
    RET(1);
}
static void DeleteFileA_(CPU *c)
{
    char p[1024];
    w64_host_path(AS(0), p, sizeof p);
    if (unlink(p)) { w64_set_last_error(errno_to_win(errno)); RET(0); }
    RET(1);
}
static void MoveFileExW_(CPU *c)
{
    char a[1024], b[1024];
    host_path_w(AW(0), a, sizeof a);
    host_path_w(AW(1), b, sizeof b);
    if (!(AU(2) & 1) && access(b, F_OK) == 0) { w64_set_last_error(ERROR_ALREADY_EXISTS); RET(0); }
    if (rename(a, b)) { w64_set_last_error(errno_to_win(errno)); RET(0); }
    RET(1);
}
static void CopyFileExW_(CPU *c)
{
    char a[1024], b[1024];
    host_path_w(AW(0), a, sizeof a);
    host_path_w(AW(1), b, sizeof b);
    int in = open(a, O_RDONLY);
    if (in < 0) { w64_set_last_error(errno_to_win(errno)); RET(0); }
    if ((AU(5) & 1) && access(b, F_OK) == 0) { close(in); w64_set_last_error(ERROR_FILE_EXISTS); RET(0); }
    int out = open(b, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (out < 0) { close(in); w64_set_last_error(errno_to_win(errno)); RET(0); }
    char buf[65536]; ssize_t n;
    while ((n = read(in, buf, sizeof buf)) > 0) if (write(out, buf, (size_t)n) != n) break;
    close(in); close(out);
    RET(1);
}

/* ------------------------------------------------------------------ find */
typedef struct { DIR *d; char dir[1024]; char pat[256]; } findobj_t;

static int wild(const char *p, const char *s)
{
    if (!strcmp(p, "*.*")) return 1;
    for (; *p; p++, s++) {
        if (*p == '*') { for (; *s; s++) if (wild(p + 1, s)) return 1; return wild(p + 1, s); }
        if (!*s) return 0;
        if (*p != '?' && ((*p | 32) != (*s | 32))) return 0;
    }
    return !*s;
}
static int find_fill(findobj_t *f, uint8_t *b)
{
    struct dirent *de;
    while ((de = readdir(f->d))) {
        if (!wild(f->pat, de->d_name)) continue;
        char full[2048];
        snprintf(full, sizeof full, "%s/%s", f->dir, de->d_name);
        memset(b, 0, 592);
        uint8_t ad[36];
        if (!fill_attr_data(full, ad)) continue;
        memcpy(b, ad, 36);
        uint16_t *wn = (uint16_t *)(b + 44);
        utf8_to_w16(de->d_name, wn, 260);
        return 1;
    }
    return 0;
}
static uint64_t find_first(const char *win, uint8_t *data)
{
    char p[1024];
    w64_host_path(win, p, sizeof p);
    findobj_t *f = calloc(1, sizeof *f);
    char *sl = strrchr(p, '/');
    if (sl) { *sl = 0; snprintf(f->dir, sizeof f->dir, "%s", p[0] ? p : "/"); snprintf(f->pat, sizeof f->pat, "%s", sl + 1); }
    else { snprintf(f->dir, sizeof f->dir, "."); snprintf(f->pat, sizeof f->pat, "%s", p); }
    /* the pattern component went through the case resolver too; take it from the original */
    const char *ow = win + strlen(win);
    while (ow > win && ow[-1] != '\\' && ow[-1] != '/') ow--;
    snprintf(f->pat, sizeof f->pat, "%s", ow);
    f->d = opendir(f->dir);
    if (!f->d) { free(f); w64_set_last_error(ERROR_PATH_NOT_FOUND); return INVALID_HANDLE; }
    if (!find_fill(f, data)) { closedir(f->d); free(f); w64_set_last_error(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE; }
    return w64_handle_new(H_FIND, f);
}
static void FindFirstFileExW_(CPU *c) { char *u = w16_to_utf8(AW(0), -1); uint64_t h = find_first(u, AP(2)); free(u); RET(h); }
static void FindFirstFileW_(CPU *c) { char *u = w16_to_utf8(AW(0), -1); uint64_t h = find_first(u, AP(1)); free(u); RET(h); }
static void FindNextFileW_(CPU *c)
{
    findobj_t *f = w64_handle_get(A(0), H_FIND);
    if (!f) RET(0);
    if (!find_fill(f, AP(1))) { w64_set_last_error(ERROR_NO_MORE_FILES); RET(0); }
    RET(1);
}
static void FindClose_(CPU *c)
{
    findobj_t *f = w64_handle_get(A(0), H_FIND);
    if (f) { closedir(f->d); free(f); w64_handle_close(A(0)); }
    RET(1);
}

/* ------------------------------------------------------------------ ntdll directory listing */
/* NtQueryDirectoryFile(handle, event, apc, apcctx, IO_STATUS_BLOCK*, buf, len, class, single,
 * UNICODE_STRING* mask, restart): .NET's FileSystemEnumerator lists directories with it
 * (FileFullDirectoryInformation). Entries 8-byte aligned, linked by NextEntryOffset. */
static int wild_match(const char *p, const char *s)
{
    for (; *p; p++, s++) {
        if (*p == '*') { for (p++; ; s++) { if (wild_match(p, s)) return 1; if (!*s) return 0; } }
        if (!*s) return 0;
        if (*p != '?' && tolower((unsigned char)*p) != tolower((unsigned char)*s)) return 0;
    }
    return !*s;
}
static void NtQueryDirectoryFile_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    uint64_t iosb = A(4), buf = A(5);
    uint32_t len = AU(6), cls = AU(7);
    int single = (uint8_t)A(8), restart = (uint8_t)A(10);
    uint64_t umask = A(9);
    if (!o || !o->is_dir) RET(0xC0000008u);                         /* STATUS_INVALID_HANDLE */
    uint32_t name_off;
    switch (cls) {
    case 1: name_off = 64; break;                                   /* FileDirectoryInformation */
    case 2: name_off = 68; break;                                   /* FileFullDirectoryInformation */
    case 3: name_off = 94; break;                                   /* FileBothDirectoryInformation */
    case 12: name_off = 12; break;                                  /* FileNamesInformation */
    case 37: name_off = 104; break;                                 /* FileIdBothDirectoryInformation */
    case 38: name_off = 80; break;                                  /* FileIdFullDirectoryInformation */
    default: w64_log("[ntdll] NtQueryDirectoryFile class %u not supported", cls); RET(0xC0000003u);
    }
    char mask[512] = "";
    if (umask && rd64(umask + 8)) {
        char *m = w16_to_utf8((const uint16_t *)(uintptr_t)rd64(umask + 8), rd16(umask) / 2);
        snprintf(mask, sizeof mask, "%s", m); free(m);
    }
    int first = !o->dirp;
    if (!o->dirp || restart) { if (o->dirp) closedir(o->dirp); o->dirp = opendir(o->path); }
    if (!o->dirp) RET(0xC0000034u);                                 /* STATUS_OBJECT_NAME_NOT_FOUND */
    uint32_t off = 0, prev = (uint32_t)-1, n = 0;
    for (;;) {
        long pos = telldir(o->dirp);
        struct dirent *de = readdir(o->dirp);
        if (!de) break;
        if (mask[0] && strcmp(mask, "*") && !wild_match(mask, de->d_name)) continue;
        uint16_t wname[520];
        utf8_to_w16(de->d_name, wname, 520);
        uint32_t nl = (uint32_t)w16len(wname) * 2;
        uint32_t need = (name_off + nl + 7) & ~7u;
        if (off + name_off + nl > len) { seekdir(o->dirp, pos); break; }
        char full[2048];
        snprintf(full, sizeof full, "%s/%s", o->path, de->d_name);
        struct stat st;
        if (stat(full, &st)) memset(&st, 0, sizeof st);
        uint64_t e = buf + off;
        memset((void *)(uintptr_t)e, 0, name_off);
        if (cls == 12) { wr32(e + 8, nl); }
        else {
            uint64_t ct = ft_from_ts(st.st_ctim), at = ft_from_ts(st.st_atim), mt = ft_from_ts(st.st_mtim);
            wr64(e + 8, mt); wr64(e + 16, at); wr64(e + 24, mt); wr64(e + 32, ct);
            uint64_t size = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;
            wr64(e + 40, size); wr64(e + 48, (size + 4095) & ~4095ull);
            wr32(e + 56, attrs_of(&st, de->d_name)); wr32(e + 60, nl);
            if (cls == 37 || cls == 38) wr64(e + (cls == 38 ? 72 : 96), (uint64_t)st.st_ino);
        }
        memcpy((void *)(uintptr_t)(e + name_off), wname, nl);
        if (prev != (uint32_t)-1) wr32(buf + prev, off - prev);
        prev = off; off += need; n++;
        if (single) break;
    }
    uint32_t status = 0;
    if (!n) status = (first && !mask[0]) ? 0xC000000Fu /* NO_SUCH_FILE */ : 0x80000006u /* NO_MORE_FILES */;
    if (!n && off == 0 && len < name_off + 2) status = 0x80000005u;            /* BUFFER_OVERFLOW */
    if (iosb) { wr64(iosb, status); wr64(iosb + 8, prev == (uint32_t)-1 ? 0 : off); }
    RET(status);
}
/* NtCreateFile(PHANDLE, access, OBJECT_ATTRIBUTES*, IO_STATUS_BLOCK*, allocsize, attrs, share,
 * disposition, options, ea, ealen): .NET opens directories for enumeration with it. NT path
 * "\??\C:\..." (optionally relative to OBJECT_ATTRIBUTES.RootDirectory). */
static void NtCreateFile_(CPU *c)
{
    uint64_t oa = A(2), iosb = A(3);
    uint32_t access = AU(1), disp = (uint32_t)w64_arg(c, 7), opts = (uint32_t)w64_arg(c, 8);
    uint64_t us = rd64(oa + 16), root = rd64(oa + 8);
    if (!us) RET(0xC000000Du);                                       /* STATUS_INVALID_PARAMETER */
    char *u = w16_to_utf8((const uint16_t *)(uintptr_t)rd64(us + 8), rd16(us) / 2);
    char *win = u;
    if (!strncmp(win, "\\??\\", 4) || !strncmp(win, "\\\\?\\", 4)) win += 4;
    char p[1024];
    fobj_t *r = root ? fobj(root) : NULL;
    if (r) snprintf(p, sizeof p, "%s/%s", r->path, win);
    else w64_host_path(win, p, sizeof p);
    for (char *q = p; *q; q++) if (*q == '\\') *q = '/';
    static const uint32_t w32disp[] = { 2, 3, 1, 4, 5, 2 };    /* SUPERSEDE..OVERWRITE_IF -> Win32 */
    uint32_t flags = (opts & 0x1) ? 0x02000000 : 0;               /* FILE_DIRECTORY_FILE: open dirs */
    uint64_t h = open_file(p, access, disp <= 5 ? w32disp[disp] : 3, flags);
    uint32_t st = 0;
    if (h == INVALID_HANDLE) {
        uint32_t e = w64_get_last_error();
        st = e == 2 ? 0xC0000034u : e == 3 ? 0xC000003Au : e == 5 ? 0xC0000022u : e == 80 ? 0xC0000035u : 0xC0000001u;
    } else if ((opts & 0x1) && !fobj(h)->is_dir) {                /* wanted a directory */
        fobj_t *o = fobj(h); close(o->fd); pthread_mutex_destroy(&o->read_mu); free(o); w64_handle_close(h); h = 0; st = 0xC0000103u;  /* NOT_A_DIRECTORY */
    }
    if (st == 0) wr64(A(0), h);
    if (iosb) { wr64(iosb, st); wr64(iosb + 8, st ? 0 : 1 /* FILE_OPENED */); }
    if (w64_trace || st) w64_log("[ntdll] NtCreateFile %s (%s) -> %#x", u, p, st);
    free(u);
    RET(st);
}
static void NtClose_(CPU *c)
{
    uint64_t h = A(0);
    fobj_t *o = w64_handle_get(h, H_FILE);
    if (o) { if (o->dirp) closedir(o->dirp); close(o->fd); pthread_mutex_destroy(&o->read_mu); free(o); w64_handle_close(h); RET(0); }
    if (w64_handle_type(h) != H_FREE) w64_handle_close(h);
    RET(0);
}
static void RtlNtStatusToDosError_(CPU *c)
{
    uint32_t s = AU(0);
    switch (s) {
    case 0: RET(0);
    case 0x80000006u: RET(18);              /* ERROR_NO_MORE_FILES */
    case 0xC000000Fu: case 0xC0000034u: RET(2);
    case 0xC000003Au: RET(3);
    case 0xC0000022u: RET(5);
    case 0xC0000008u: RET(6);
    case 0x80000005u: RET(234);
    }
    RET(317);                               /* ERROR_MR_MID_NOT_FOUND */
}

/* ------------------------------------------------------------------ CloseHandle */
int w64_close_waitable(uint64_t h);
static void CloseHandle_(CPU *c)
{
    uint64_t h = A(0);
    fobj_t *o = w64_handle_get(h, H_FILE);
    if (o) { if (o->dirp) closedir(o->dirp); close(o->fd); pthread_mutex_destroy(&o->read_mu); free(o); w64_handle_close(h); RET(1); }
    mapobj_t *m = w64_handle_get(h, H_MAPPING);
    if (m) { free(m); w64_handle_close(h); RET(1); }
    if (w64_close_waitable(h)) RET(1);
    if (w64_handle_type(h) != H_FREE) { w64_handle_close(h); RET(1); }
    RET(1);
}

/* ------------------------------------------------------------------ paths & dirs */
static uint16_t g_cwd_w[260];
static int put_w(uint64_t buf, uint32_t cap, const char *s)
{
    int need = utf8_to_w16(s, NULL, 0);
    if ((uint32_t)need > cap) return need;
    utf8_to_w16(s, (uint16_t *)(uintptr_t)buf, (int)cap);
    return need - 1;
}
static int put_a(uint64_t buf, uint32_t cap, const char *s)
{
    size_t n = strlen(s);
    if (n + 1 > cap) return (int)n + 1;
    memcpy((void *)(uintptr_t)buf, s, n + 1);
    return (int)n;
}
static void GetCurrentDirectoryW_(CPU *c)
{
    (void)g_cwd_w;
    char cur[1024];
    pthread_mutex_lock(&g_cwd_mu);
    snprintf(cur, sizeof cur, "%s", g_cwd);
    pthread_mutex_unlock(&g_cwd_mu);
    RET(put_w(A(1), AU(0), cur));
}
static void GetCurrentDirectoryA_(CPU *c)
{
    char cur[1024];
    pthread_mutex_lock(&g_cwd_mu);
    snprintf(cur, sizeof cur, "%s", g_cwd);
    pthread_mutex_unlock(&g_cwd_mu);
    RET(put_a(A(1), AU(0), cur));
}
static int set_cwd_utf8(const char *in)
{
    if (!in || !*in) return 0;
    char norm[1024];
    full_path(in, norm, sizeof norm);
    size_t l = strlen(norm);
    while (l > 3 && (norm[l - 1] == '\\' || norm[l - 1] == '/')) norm[--l] = 0;
    pthread_mutex_lock(&g_cwd_mu);
    snprintf(g_cwd, sizeof g_cwd, "%s", norm);
    pthread_mutex_unlock(&g_cwd_mu);
    return 1;
}
static void SetCurrentDirectoryW_(CPU *c)
{
    char *u = w16_to_utf8(AW(0), -1);
    int ok = set_cwd_utf8(u);
    free(u);
    RET(ok);
}
static void SetCurrentDirectoryA_(CPU *c) { RET(set_cwd_utf8(AS(0))); }
static void GetTempPathW_(CPU *c) { RET(put_w(A(1), AU(0), "C:\\Temp\\")); }
static void GetTempPathA_(CPU *c) { RET(put_a(A(1), AU(0), "C:\\Temp\\")); }

static void full_path(const char *in, char *out, size_t cap)
{
    char t[1024];
    if (in[0] && in[1] == ':') snprintf(t, sizeof t, "%s", in);
    else if (in[0] == '\\' || in[0] == '/') {
        if (in[0] == '/' && in[1] != '/') snprintf(t, sizeof t, "%s", in);     /* host absolute */
        else snprintf(t, sizeof t, "C:%s", in);
    } else {
        pthread_mutex_lock(&g_cwd_mu);
        snprintf(t, sizeof t, "%s\\%s", g_cwd, in);
        pthread_mutex_unlock(&g_cwd_mu);
    }
    /* normalise separators (keep host paths with '/') and resolve . and .. */
    int host = t[0] == '/';
    char *parts[256]; int np = 0;
    char buf[1024]; snprintf(buf, sizeof buf, "%s", host ? t + 1 : t + 3);
    char *save = NULL;
    for (char *s = strtok_r(buf, "\\/", &save); s; s = strtok_r(NULL, "\\/", &save)) {
        if (!strcmp(s, ".")) continue;
        if (!strcmp(s, "..")) { if (np) np--; continue; }
        if (np < 256) parts[np++] = s;
    }
    size_t o = 0;
    if (host) o += (size_t)snprintf(out + o, cap - o, "/");
    else o += (size_t)snprintf(out + o, cap - o, "%c:\\", t[0]);
    for (int i = 0; i < np && o < cap; i++) o += (size_t)snprintf(out + o, cap - o, "%s%s", parts[i], i + 1 < np ? (host ? "/" : "\\") : "");
    size_t l = strlen(in);
    if (l && (in[l - 1] == '\\' || in[l - 1] == '/') && o + 1 < cap && np) { out[o++] = host ? '/' : '\\'; out[o] = 0; }
}
static void GetFullPathNameW_(CPU *c)
{
    char *u = w16_to_utf8(AW(0), -1);
    char o[1024];
    full_path(u, o, sizeof o);
    free(u);
    int r = put_w(A(2), AU(1), o);
    if (A(3) && r < (int)AU(1)) {
        uint16_t *w = (uint16_t *)AP(2);
        int last = -1;
        for (int i = 0; w[i]; i++) if (w[i] == '\\' || w[i] == '/') last = i;
        wr64(A(3), w[last + 1] ? A(2) + 2 * (uint64_t)(last + 1) : 0);
    }
    RET(r);
}
static void GetFullPathNameA_(CPU *c)
{
    char o[1024];
    full_path(AS(0), o, sizeof o);
    int r = put_a(A(2), AU(1), o);
    if (A(3) && r < (int)AU(1)) {
        const char *s = AS(2), *l = strrchr(s, '\\');
        wr64(A(3), l && l[1] ? (uint64_t)(uintptr_t)(l + 1) : 0);
    }
    RET(r);
}
static void GetDiskFreeSpaceW_(CPU *c)
{
    if (A(1)) wr32(A(1), 8);
    if (A(2)) wr32(A(2), 512);
    if (A(3)) wr32(A(3), 0x01000000);
    if (A(4)) wr32(A(4), 0x02000000);
    RET(1);
}
static void GetLogicalDrives_(CPU *c) { RET(1u << 2); }

/* ------------------------------------------------------------------ console / std handles */
static void GetStdHandle_(CPU *c)
{
    int32_t n = AI(0);
    RET(n == -10 ? STD_IN : n == -11 ? STD_OUT : n == -12 ? STD_ERR : INVALID_HANDLE);
}
static void SetStdHandle_(CPU *c) { RET(1); }
static void GetConsoleMode_(CPU *c) { RET(0); }
static void GetConsoleOutputCP_(CPU *c) { RET(65001); }
static void AttachConsole_(CPU *c) { RET(0); }
static void SetConsoleCtrlHandler_(CPU *c) { RET(1); }
static void WriteConsoleW_(CPU *c)
{
    char *u = w16_to_utf8(AW(1), (int)AU(2));
    w64_log("[guest] %s", u);
    free(u);
    if (A(3)) wr32(A(3), AU(2));
    RET(1);
}
static void ReadConsoleW_(CPU *c) { if (A(3)) wr32(A(3), 0); RET(0); }
static void LockFile_(CPU *c) { RET(1); }
static void UnlockFile_(CPU *c) { RET(1); }
static void LockFileEx_(CPU *c) { RET(1); }
static void UnlockFileEx_(CPU *c) { RET(1); }
static void AreFileApisANSI_(CPU *c) { RET(1); }
static void DeviceIoControl_(CPU *c) { w64_set_last_error(1); RET(0); }
static void GetOverlappedResult_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    uint64_t ov = A(1);
    if (!o || !ov) { w64_set_last_error(ERROR_INVALID_HANDLE); RET(0); }
    uint64_t status = rd64(ov);
    if (status == 0x103u) {
        uint64_t event = rd64(ov + 24) & ~1ull;
        if (!AU(3)) {
            w64_set_last_error(996 /* ERROR_IO_INCOMPLETE */); RET(0);
        }
        if (event) {
            if (w64_wait_objs(1, &event, 0, 0xFFFFFFFFu) != 0) {
                w64_set_last_error(996 /* ERROR_IO_INCOMPLETE */); RET(0);
            }
        } else {
            /* Event-less OVERLAPPED PAK reads complete on a worker. The
             * worker stores Internal/InternalHigh before broadcasting while
             * holding this mutex, so the predicate avoids lost wakeups. */
            pthread_mutex_lock(&g_async_read_mu);
            while (rd64(ov) == 0x103u)
                pthread_cond_wait(&g_async_read_cv, &g_async_read_mu);
            pthread_mutex_unlock(&g_async_read_mu);
        }
        status = rd64(ov);
    }
    if (status != 0) {
        w64_set_last_error(status == 0xC0000011u ? 38 /* ERROR_HANDLE_EOF */ : 31 /* ERROR_GEN_FAILURE */);
        RET(0);
    }
    if (A(2)) wr32(A(2), (uint32_t)rd64(ov + 8));
    RET(1);
}
static void CancelIo_(CPU *c) { RET(1); }

/* CopyFileW(src, dst, failIfExists) -> CopyFileExW semantics */
static void CopyFileW_(CPU *c)
{
    char a[1024], b[1024];
    host_path_w(AW(0), a, sizeof a);
    host_path_w(AW(1), b, sizeof b);
    int in = open(a, O_RDONLY);
    if (in < 0) { w64_set_last_error(errno_to_win(errno)); RET(0); }
    if (AU(2) && access(b, F_OK) == 0) { close(in); w64_set_last_error(ERROR_FILE_EXISTS); RET(0); }
    int out = open(b, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (out < 0) { close(in); w64_set_last_error(errno_to_win(errno)); RET(0); }
    char buf[65536]; ssize_t n;
    while ((n = read(in, buf, sizeof buf)) > 0) if (write(out, buf, (size_t)n) != n) break;
    close(in); close(out);
    RET(1);
}
/* ReplaceFileW(replaced, replacement, backup, flags, ...): rename replacement over replaced */
static void ReplaceFileW_(CPU *c)
{
    char a[1024], b[1024];
    host_path_w(AW(0), a, sizeof a);
    host_path_w(AW(1), b, sizeof b);
    if (A(2)) { char k[1024]; host_path_w(AW(2), k, sizeof k); rename(a, k); }
    if (rename(b, a)) { w64_set_last_error(errno_to_win(errno)); RET(0); }
    RET(1);
}
static void SetFileAttributesW_(CPU *c) { RET(1); }
static void SetFileTime_(CPU *c) { RET(1); }
/* BY_HANDLE_FILE_INFORMATION: attrs 0, ctime 4, atime 12, mtime 20, serial 28, sizeHi 32, sizeLo 36, links 40, idxHi 44, idxLo 48 */
static void GetFileInformationByHandle_(CPU *c)
{
    fobj_t *o = fobj(A(0));
    struct stat st;
    if (!o || fstat(o->fd, &st)) { w64_set_last_error(ERROR_INVALID_HANDLE); RET(0); }
    uint8_t *b = AP(1);
    memset(b, 0, 52);
    uint32_t a = attrs_of(&st, o->path); memcpy(b, &a, 4);
    uint64_t t = ft_from_ts(st.st_ctim); memcpy(b + 4, &t, 8);
    t = ft_from_ts(st.st_atim); memcpy(b + 12, &t, 8);
    t = ft_from_ts(st.st_mtim); memcpy(b + 20, &t, 8);
    uint32_t v = (uint32_t)st.st_dev; memcpy(b + 28, &v, 4);
    v = (uint32_t)((uint64_t)st.st_size >> 32); memcpy(b + 32, &v, 4);
    v = (uint32_t)st.st_size; memcpy(b + 36, &v, 4);
    v = (uint32_t)st.st_nlink; memcpy(b + 40, &v, 4);
    v = (uint32_t)((uint64_t)st.st_ino >> 32); memcpy(b + 44, &v, 4);
    v = (uint32_t)st.st_ino; memcpy(b + 48, &v, 4);
    RET(1);
}
/* GetTempFileNameW(dir, prefix, unique, out): <dir>\<pre><hex>.tmp, created empty when unique == 0 */
static void GetTempFileNameW_(CPU *c)
{
    char *d = w16_to_utf8(AW(0), -1), *p = A(1) ? w16_to_utf8(AW(1), -1) : strdup("tmp");
    static unsigned ctr;
    unsigned u = AU(2) ? AU(2) : ((unsigned)getpid() * 31u + ++ctr) & 0xFFFF;
    char win[1200];
    snprintf(win, sizeof win, "%s%s%.3s%X.tmp", d, (*d && d[strlen(d) - 1] == '\\') ? "" : "\\", p, u);
    if (!AU(2)) { char hp[1200]; w64_host_path(win, hp, sizeof hp); int fd = open(hp, O_WRONLY | O_CREAT, 0666); if (fd >= 0) close(fd); }
    utf8_to_w16(win, (uint16_t *)AP(3), 260);
    free(d); free(p);
    RET(u);
}
static const w64_export_t k32_file_exports[] = {
    { "KERNEL32.dll", "CopyFileW", CopyFileW_ },
    { "KERNEL32.dll", "ReplaceFileW", ReplaceFileW_ },
    { "KERNEL32.dll", "SetFileAttributesW", SetFileAttributesW_ },
    { "KERNEL32.dll", "SetFileTime", SetFileTime_ },
    { "KERNEL32.dll", "GetFileInformationByHandle", GetFileInformationByHandle_ },
    { "KERNEL32.dll", "GetTempFileNameW", GetTempFileNameW_ },
    { "KERNEL32.dll", "CreateFileW", CreateFileW_ },
    { "KERNEL32.dll", "CreateFileA", CreateFileA_ },
    { "KERNEL32.dll", "ReadFile", ReadFile_ },
    { "KERNEL32.dll", "WriteFile", WriteFile_ },
    { "KERNEL32.dll", "SetFilePointer", SetFilePointer_ },
    { "KERNEL32.dll", "SetFilePointerEx", SetFilePointerEx_ },
    { "KERNEL32.dll", "GetFileSize", GetFileSize_ },
    { "KERNEL32.dll", "GetFileSizeEx", GetFileSizeEx_ },
    { "KERNEL32.dll", "GetFileType", GetFileType_ },
    { "KERNEL32.dll", "SetEndOfFile", SetEndOfFile_ },
    { "KERNEL32.dll", "FlushFileBuffers", FlushFileBuffers_ },
    { "KERNEL32.dll", "GetFileTime", GetFileTime_ },
    { "KERNEL32.dll", "GetFileInformationByHandleEx", GetFileInformationByHandleEx_ },
    { "KERNEL32.dll", "SetFileInformationByHandle", SetFileInformationByHandle_ },
    { "KERNEL32.dll", "CreateFileMappingW", CreateFileMappingW_ },
    { "KERNEL32.dll", "MapViewOfFile", MapViewOfFile_ },
    { "KERNEL32.dll", "UnmapViewOfFile", UnmapViewOfFile_ },
    { "KERNEL32.dll", "FlushViewOfFile", FlushViewOfFile_ },
    { "KERNEL32.dll", "GetFileAttributesW", GetFileAttributesW_ },
    { "KERNEL32.dll", "GetFileAttributesA", GetFileAttributesA_ },
    { "KERNEL32.dll", "GetFileAttributesExW", GetFileAttributesExW_ },
    { "KERNEL32.dll", "CreateDirectoryW", CreateDirectoryW_ },
    { "KERNEL32.dll", "RemoveDirectoryW", RemoveDirectoryW_ },
    { "KERNEL32.dll", "DeleteFileW", DeleteFileW_ },
    { "KERNEL32.dll", "DeleteFileA", DeleteFileA_ },
    { "KERNEL32.dll", "MoveFileExW", MoveFileExW_ },
    { "KERNEL32.dll", "CopyFileExW", CopyFileExW_ },
    { "KERNEL32.dll", "FindFirstFileExW", FindFirstFileExW_ },
    { "KERNEL32.dll", "FindFirstFileW", FindFirstFileW_ },
    { "KERNEL32.dll", "FindNextFileW", FindNextFileW_ },
    { "KERNEL32.dll", "FindClose", FindClose_ },
    { "KERNEL32.dll", "CloseHandle", CloseHandle_ },
    { "KERNEL32.dll", "GetCurrentDirectoryW", GetCurrentDirectoryW_ },
    { "KERNEL32.dll", "GetCurrentDirectoryA", GetCurrentDirectoryA_ },
    { "KERNEL32.dll", "SetCurrentDirectoryW", SetCurrentDirectoryW_ },
    { "KERNEL32.dll", "SetCurrentDirectoryA", SetCurrentDirectoryA_ },
    { "KERNEL32.dll", "GetTempPathW", GetTempPathW_ },
    { "KERNEL32.dll", "GetTempPathA", GetTempPathA_ },
    { "KERNEL32.dll", "GetFullPathNameW", GetFullPathNameW_ },
    { "KERNEL32.dll", "GetFullPathNameA", GetFullPathNameA_ },
    { "KERNEL32.dll", "GetDiskFreeSpaceW", GetDiskFreeSpaceW_ },
    { "KERNEL32.dll", "GetDiskFreeSpaceA", GetDiskFreeSpaceW_ },
    { "KERNEL32.dll", "GetLogicalDrives", GetLogicalDrives_ },
    { "KERNEL32.dll", "GetStdHandle", GetStdHandle_ },
    { "KERNEL32.dll", "SetStdHandle", SetStdHandle_ },
    { "KERNEL32.dll", "GetConsoleMode", GetConsoleMode_ },
    { "KERNEL32.dll", "GetConsoleOutputCP", GetConsoleOutputCP_ },
    { "KERNEL32.dll", "AttachConsole", AttachConsole_ },
    { "KERNEL32.dll", "SetConsoleCtrlHandler", SetConsoleCtrlHandler_ },
    { "KERNEL32.dll", "WriteConsoleW", WriteConsoleW_ },
    { "KERNEL32.dll", "ReadConsoleW", ReadConsoleW_ },
    { "KERNEL32.dll", "LockFile", LockFile_ },
    { "KERNEL32.dll", "UnlockFile", UnlockFile_ },
    { "KERNEL32.dll", "LockFileEx", LockFileEx_ },
    { "KERNEL32.dll", "UnlockFileEx", UnlockFileEx_ },
    { "KERNEL32.dll", "AreFileApisANSI", AreFileApisANSI_ },
    { "KERNEL32.dll", "DeviceIoControl", DeviceIoControl_ },
    { "KERNEL32.dll", "GetOverlappedResult", GetOverlappedResult_ },
    { "KERNEL32.dll", "CancelIo", CancelIo_ },
    { "ntdll.dll", "NtQueryDirectoryFile", NtQueryDirectoryFile_ },
    { "ntdll.dll", "NtCreateFile", NtCreateFile_ }, { "ntdll.dll", "NtClose", NtClose_ }, { "ntdll.dll", "RtlNtStatusToDosError", RtlNtStatusToDosError_ },
    { 0 }
};

__attribute__((constructor)) static void k32_file_init(void) { w64_register(k32_file_exports); }
