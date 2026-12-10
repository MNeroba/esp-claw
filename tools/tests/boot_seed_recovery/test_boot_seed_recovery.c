/* Native regression of the actual boot seeding block and staged writer. */
#define _GNU_SOURCE
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "esp_log.h"
#include "claw_utils_file.h"

static const char *TAG = "app_fs";
static char base[256], system_root[256], data_root[256], seed[256], target[256], txn_dir[300], stage[320], journal[320];
static unsigned char payload[1500];
static const char original[] = "user-modified content";
static FILE *source_stream;
static bool fail_malloc, fail_calloc, fail_open, fail_fdopen, fail_source_open, fail_source_close;
static bool fail_write, fail_flush, fail_sync, fail_dest_close, fail_dst_stat, fail_src_stat;
static bool fail_opendir, fail_nested_opendir, fail_readdir, fail_closedir, fail_mkdir;
static bool fail_rename, moved_error, rival_at_rename, exit_after_read, exit_after_rename;
static bool read_error, stall_read;
static unsigned read_calls, fail_read_at, fstat_calls, fail_fstat_at;

void *__real_malloc(size_t size);
void *__real_calloc(size_t n, size_t size);
int __real_open(const char *path, int flags, ...);
FILE *__real_fdopen(int fd, const char *mode);
FILE *__real_fopen(const char *path, const char *mode);
size_t __real_fread(void *p, size_t size, size_t n, FILE *f);
int __real_ferror(FILE *f);
int __real_fstat(int fd, struct stat *st);
int __real_fclose(FILE *f);
size_t __real_fwrite(const void *p, size_t size, size_t n, FILE *f);
int __real_fflush(FILE *f);
int __real_fsync(int fd);
int __real_stat(const char *path, struct stat *st);
int __real_mkdir(const char *path, mode_t mode);
DIR *__real_opendir(const char *path);
struct dirent *__real_readdir(DIR *d);
int __real_closedir(DIR *d);
int __real_rename(const char *src, const char *dst);
int __real_unlink(const char *path);

static void put(const char *path, const void *bytes, size_t len) {
    FILE *f = __real_fopen(path, "wb"); assert(f);
    assert(__real_fwrite(bytes, 1, len, f) == len && !__real_fclose(f));
}
static void expect(const char *path, const void *bytes, size_t len) {
    FILE *f = __real_fopen(path, "rb"); assert(f);
    unsigned char b[257]; size_t off = 0, n;
    while ((n = __real_fread(b, 1, sizeof(b), f)) != 0) {
        assert(n <= len - off && !memcmp(b, (const unsigned char *)bytes + off, n)); off += n;
    }
    assert(off == len && !__real_ferror(f) && !__real_fclose(f));
}
static void absent(const char *path) { struct stat st; assert(__real_stat(path, &st) != 0 && errno == ENOENT); }
static void is_dir(const char *path) { struct stat st; assert(!__real_stat(path, &st) && S_ISDIR(st.st_mode)); }
void *__wrap_malloc(size_t n) { if (fail_malloc) { errno=ENOMEM; return NULL; } return __real_malloc(n); }
void *__wrap_calloc(size_t n, size_t size) { if (fail_calloc) { errno=ENOMEM; return NULL; } return __real_calloc(n,size); }
int __wrap_open(const char *path, int flags, ...) {
    if (!strcmp(path, journal)) return __real_open(path, flags, 0600);
    assert(!strcmp(path, stage) && !(flags & O_TRUNC) && (flags & O_EXCL));
    if (fail_open) { errno=ENOSPC; return -1; } return __real_open(path, flags, 0600);
}
FILE *__wrap_fdopen(int fd, const char *mode) { if (fail_fdopen) { errno=ENOMEM; return NULL; } return __real_fdopen(fd, mode); }
FILE *__wrap_fopen(const char *path, const char *mode) {
    assert(!strcmp(mode, "rb") && !strncmp(path, system_root, strlen(system_root)));
    if (fail_source_open) { errno=EIO; return NULL; }
    source_stream=__real_fopen(path,mode); return source_stream;
}
size_t __wrap_fread(void *p, size_t size, size_t n, FILE *f) {
    if (f == source_stream && ++read_calls == fail_read_at) { read_error=true; errno=EIO; return 0; }
    if (f == source_stream && stall_read) return 0;
    size_t count=__real_fread(p,size,n,f);
    if (exit_after_read && read_calls == 2) _exit(70);
    return count;
}
int __wrap_ferror(FILE *f) { return (f == source_stream && read_error) || __real_ferror(f); }
int __wrap_fstat(int fd, struct stat *st) {
    int rc=__real_fstat(fd,st); if (!rc && ++fstat_calls == fail_fstat_at) st->st_size++; return rc;
}
int __wrap_fclose(FILE *f) {
    bool source=f==source_stream; if (source) source_stream=NULL;
    int rc=__real_fclose(f);
    if ((source && fail_source_close) || (!source && fail_dest_close)) { errno=EIO; return EOF; }
    return rc;
}
size_t __wrap_fwrite(const void *p,size_t size,size_t n,FILE *f) {
    if (fail_write && n) { errno=ENOSPC; return __real_fwrite(p,size,n-1,f); } return __real_fwrite(p,size,n,f);
}
int __wrap_fflush(FILE *f) { if(fail_flush){errno=ENOSPC;return EOF;} return __real_fflush(f); }
int __wrap_fsync(int fd) { if(fail_sync){errno=EIO;return -1;} return __real_fsync(fd); }
int __wrap_stat(const char *path, struct stat *st) {
    if ((fail_dst_stat && !strcmp(path,target)) || (fail_src_stat && !strcmp(path,seed))) { errno=EIO; return -1; }
    return __real_stat(path,st);
}
int __wrap_mkdir(const char *path, mode_t mode) {
    if (fail_mkdir) { errno=ENOSPC;return -1; } return __real_mkdir(path,mode);
}
DIR *__wrap_opendir(const char *path) {
    if (fail_opendir) {errno=EIO;return NULL;}
    if (fail_nested_opendir && strcmp(path,system_root)) {errno=ENOENT;return NULL;}
    return __real_opendir(path);
}
struct dirent *__wrap_readdir(DIR *d) { if(fail_readdir){errno=EIO;return NULL;} return __real_readdir(d); }
int __wrap_closedir(DIR *d) { int rc=__real_closedir(d); if(fail_closedir){errno=EIO;return -1;} return rc; }
int __wrap_rename(const char *src, const char *dst) {
    assert(!strcmp(src,stage) && !strcmp(dst,target));
    if (fail_rename) { errno=EIO; return -1; }
    if (rival_at_rename) put(target,original,sizeof(original)-1);
    struct stat st; if (__real_stat(dst,&st)==0) {errno=EEXIST;return -1;}
    if (errno!=ENOENT)return -1;
    int rc=__real_rename(src,dst);
    if (!rc && exit_after_rename) _exit(71);
    if (!rc && moved_error) {errno=EIO;return -1;}
    return rc;
}
int __wrap_unlink(const char *path) {
    assert(!strncmp(path, txn_dir, strlen(txn_dir)));
    return __real_unlink(path);
}
#include "recovery.inc"

static void join(char *out,size_t cap,const char *prefix,const char *suffix) { int n=snprintf(out,cap,"%s%s",prefix,suffix);assert(n>=0 && (size_t)n<cap); }
static void select_paths(const char *src_suffix,const char *dst_suffix) {
    join(seed,sizeof(seed),system_root,src_suffix);join(target,sizeof(target),data_root,dst_suffix);
    join(txn_dir,sizeof(txn_dir),target,".claw-txn");join(stage,sizeof(stage),txn_dir,"/new");join(journal,sizeof(journal),txn_dir,"/journal");
}
static void reset(void) {
    assert(!source_stream);
    fail_malloc=fail_calloc=fail_open=fail_fdopen=fail_source_open=fail_source_close=false;
    fail_write=fail_flush=fail_sync=fail_dest_close=fail_dst_stat=fail_src_stat=false;
    fail_opendir=fail_nested_opendir=fail_readdir=fail_closedir=fail_mkdir=false;
    fail_rename=moved_error=rival_at_rename=exit_after_read=exit_after_rename=false;
    read_error=stall_read=false; read_calls=fail_read_at=fstat_calls=fail_fstat_at=0;
}
static void remove_file(const char *p) {if(__real_unlink(p)!=0)assert(errno==ENOENT);}
static void remove_dir(const char *p) {if(rmdir(p)!=0)assert(errno==ENOENT);}
static void fresh(void) {reset();remove_file(stage);remove_file(journal);remove_dir(txn_dir);remove_file(target);put(seed,payload,sizeof(payload));}
static esp_err_t run(void) {return recover_missing_files(system_root,data_root);}
static void failed_clean(void) {reset();absent(target);absent(txn_dir);expect(seed,payload,sizeof(payload));}

int main(void) {
    char tmp[]="/tmp/claw-boot-seed-XXXXXX";assert(mkdtemp(tmp));
    join(base,sizeof(base),tmp,"");join(system_root,sizeof(system_root),base,"/system");join(data_root,sizeof(data_root),base,"/data");
    assert(!__real_mkdir(system_root,0755)&&!__real_mkdir(data_root,0755));
    select_paths("/seed","/seed");for(size_t i=0;i<sizeof(payload);i++)payload[i]=(unsigned char)(i*19u);
    fresh();assert(run()==ESP_OK);expect(target,payload,sizeof(payload));absent(txn_dir);expect(seed,payload,sizeof(payload));
    put(target,original,sizeof(original)-1);assert(run()==ESP_OK);expect(target,original,sizeof(original)-1);
    put(target,"",0);assert(run()==ESP_OK);expect(target,"",0); /* never reseed a corrupt/empty existing file */
    fresh();put(seed,"",0);assert(run()==ESP_OK);expect(target,"",0);absent(txn_dir);
    puts("PASS: binary/empty seed, repeat boot and existing content preservation");

    for(unsigned i=0;i<12;i++){
        fresh();bool *faults[]={&fail_malloc,&fail_calloc,&fail_open,&fail_fdopen,&fail_source_open,&fail_source_close,
            &fail_write,&fail_flush,&fail_sync,&fail_dest_close,&fail_rename,&stall_read};*faults[i]=true;
        assert(run()!=ESP_OK);failed_clean();assert(run()==ESP_OK);expect(target,payload,sizeof(payload));
    }
    fresh();fail_read_at=2;assert(run()!=ESP_OK);assert(read_calls==2);failed_clean();
    fresh();fail_fstat_at=1;assert(run()!=ESP_OK);failed_clean();
    fresh();fail_fstat_at=2;assert(run()!=ESP_OK);failed_clean();
    puts("PASS: allocation/open/read/length/close/write/sync/rename faults, safe retry after clean abort");

    fresh();fail_dst_stat=true;assert(run()!=ESP_OK);failed_clean();
    fresh();fail_src_stat=true;assert(run()!=ESP_OK);failed_clean();
    fresh();fail_opendir=true;assert(run()!=ESP_OK);failed_clean();
    fresh();fail_readdir=true;assert(run()!=ESP_OK);failed_clean();
    fresh();fail_closedir=true;assert(run()!=ESP_OK);reset();expect(target,payload,sizeof(payload));
    fresh();char missing[256];join(missing,sizeof(missing),base,"/absent");assert(recover_missing_files(missing,data_root)==ESP_OK);absent(target);
    puts("PASS: traversal/stat faults, optional absent seed root and close failure reporting");

    fresh();assert(!__real_mkdir(txn_dir,0755));put(stage,original,sizeof(original)-1);
    assert(run()==ESP_ERR_INVALID_STATE);absent(target);expect(stage,original,sizeof(original)-1);
    fresh();rival_at_rename=true;assert(run()==ESP_ERR_INVALID_STATE);reset();expect(target,original,sizeof(original)-1);expect(stage,payload,sizeof(payload));
    fresh();moved_error=true;assert(run()==ESP_ERR_INVALID_STATE);reset();expect(target,payload,sizeof(payload));is_dir(txn_dir);absent(stage);
    assert(run()==ESP_OK);is_dir(txn_dir);expect(target,payload,sizeof(payload));
    for(int i=0;i<2;i++){
        fresh();pid_t child=fork();assert(child>=0);
        if(!child){exit_after_read=i==0;exit_after_rename=i==1;(void)run();_exit(72);}
        int result;assert(waitpid(child,&result,0)==child&&WIFEXITED(result)&&WEXITSTATUS(result)==(i==0?70:71));
        is_dir(txn_dir);
        if(i==0){absent(target);struct stat st;assert(!__real_stat(stage,&st));assert(run()==ESP_ERR_INVALID_STATE);absent(target);}
        else{expect(target,payload,sizeof(payload));absent(stage);assert(run()==ESP_OK);}
        is_dir(txn_dir);
    }
    puts("PASS: retained foreign/ambiguous/interrupted transactions and FAT-style rival collision");

    fresh();remove_file(seed);char src_dir[256],dst_dir[256];join(src_dir,sizeof(src_dir),system_root,"/nested");join(dst_dir,sizeof(dst_dir),data_root,"/nested");
    assert(!__real_mkdir(src_dir,0755));select_paths("/nested/seed","/nested/seed");put(seed,payload,sizeof(payload));
    fail_mkdir=true;assert(run()!=ESP_OK);reset();absent(dst_dir);
    put(dst_dir,original,sizeof(original)-1);assert(run()==ESP_ERR_INVALID_STATE);expect(dst_dir,original,sizeof(original)-1);remove_file(dst_dir);
    fail_nested_opendir=true;assert(run()!=ESP_OK);reset();is_dir(dst_dir);absent(target);
    assert(run()==ESP_OK);expect(target,payload,sizeof(payload));absent(txn_dir);
    remove_file(target);assert(!__real_mkdir(target,0755));assert(run()==ESP_ERR_INVALID_STATE);is_dir(target);remove_dir(target);
    remove_file(seed);remove_dir(src_dir);remove_dir(dst_dir);
    char src_deep[256],dst_deep[256];join(src_deep,sizeof(src_deep),system_root,"");join(dst_deep,sizeof(dst_deep),data_root,"");
    for(int i=0;i<9;i++){strcat(src_deep,"/d");assert(!__real_mkdir(src_deep,0755));strcat(dst_deep,"/d");}
    assert(run()==ESP_ERR_INVALID_SIZE);absent(dst_deep);
    for(int i=0;i<9;i++){remove_dir(src_deep);remove_dir(dst_deep);src_deep[strlen(src_deep)-2]=0;dst_deep[strlen(dst_deep)-2]=0;}
    char too_long[300];memset(too_long,'x',sizeof(too_long)-1);too_long[sizeof(too_long)-1]=0;
    assert(recover_missing_files(too_long,data_root)==ESP_ERR_INVALID_SIZE);
    char long_name[241];memset(long_name,'a',sizeof(long_name)-1);long_name[sizeof(long_name)-1]=0;
    char long_file[512];join(long_file,sizeof(long_file),system_root,"/");strcat(long_file,long_name);put(long_file,"x",1);
    assert(run()==ESP_ERR_INVALID_SIZE);remove_file(long_file);
    assert(!rmdir(system_root)&&!rmdir(data_root)&&!rmdir(base));
    puts("PASS: nested seeds, directory conflicts, bounded recursion and path length");
    return 0;
}
