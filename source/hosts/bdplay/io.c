/* The io thread of apl_meda_bdplay with Helper: the engines' file
 * probes and the stick's listings through the
 * firmware's own libufs, off the controller's thread. One thread, ub_io_main, started by the composition root
 * (lifecycle.c) before the controller. It calls only libufs, the engines' probe(), the sysfs identity, flock
 * on the store's lock file, its own wake, io_q_lock and ub_ctl_wake(); never life_lock, hook_q_lock, an engine
 * control lock, the presenter, the bus or controller state. A stock libufs call can block it on slow media,
 * never with a lock of ours held, and the store's lock is never held between two slices.
 *
 * Its state: the queue it shares with the controller (struct ub_io_q, under io_q_lock, a level-1 leaf held
 * for RAM work only), and the running listing (struct ub_io_ctx, the io thread's alone: the chain's cursor,
 * the flat walk's folder queue, the request's lock descriptor and first identity, its busy attempts). */
#define _GNU_SOURCE
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>
#include "hosts/bdplay/io.h"
#include "platform/os/payload_time.h"
#include "platform/os/precision_wake.h"
#include "platform/store/ident.h"
#include "lib/subtext/include/ub_subtext_sniff.h"
#include "lib/subtext/include/ub_subtext_looks.h"   /* UB_ST_BUNDLED_FONT_DIR */
extern int UFS_OpenDir(const char *, uint32_t *);
/* stock 1.82/1.85: entry >= 288 B; *result = entry, or NULL at the end; on an error
 * *result is not written */
extern int UFS_ReadDir(uint32_t, void *, void **);
extern int UFS_CloseDir(uint32_t);
extern int UFS_GetMediaInfo(const char *, void *);
/* a .txt's first bytes, read as the engines' probes read a file on this thread (UFS_Init, open, read, close; the
 * signatures apl_meda_bdplay 1.82/1.85 uses) */
#ifndef UB_HOST_TEST
extern int UFS_Init(void);
extern int UFS_Open(const char *, uint32_t, uint32_t, uint32_t *);
extern int UFS_Read(uint32_t, void *, uint64_t, uint64_t *);
extern int UFS_Close(uint32_t);
static int io_file_init(void){return UFS_Init();}
static int io_file_open(const char *p,uint32_t *h){return UFS_Open(p,0,0,h);}
static int io_file_read(uint32_t h,void *b,uint64_t n,uint64_t *got){return UFS_Read(h,b,n,got);}
static int io_file_close(uint32_t h){return UFS_Close(h);}
#else
/* host tests: the file calls a test gives (none: no file opens, so no .txt is listed) */
static struct { int (*init)(void); int (*open)(const char *,uint32_t *); int (*read)(uint32_t,void *,uint64_t,uint64_t *); int (*close)(uint32_t); } io_test_file;
static int io_file_init(void){return io_test_file.init?io_test_file.init():0;}
static int io_file_open(const char *p,uint32_t *h){return io_test_file.open?io_test_file.open(p,h):-1;}
static int io_file_read(uint32_t h,void *b,uint64_t n,uint64_t *got){*got=0;return io_test_file.read?io_test_file.read(h,b,n,got):-1;}
static int io_file_close(uint32_t h){return io_test_file.close?io_test_file.close(h):0;}
#endif
#define UB_TXT_SNIFFS 16u                  /* .txt files read per folder (4 KiB each); more are left out and said */
#define UB_FLAT_DIRS 64u
#define UB_FLAT_ENTRIES 4096u
#define FLAT_TOO_MANY (-1)
#define FLAT_MORE (-7)                     /* the flat walk has folders left (one slice done) */
enum { TOO_MANY_FILES=1, TOO_MANY_FOLDERS, TOO_MANY_ENTRIES };   /* more than UB_MAX_ITEMS files, UB_FLAT_DIRS folders, UB_FLAT_ENTRIES entries */
/* The "All" view's words: bdplay alone writes them; the menu shows them as they come */
#define FLAT_FILES_WORDS "More than 64 subtitle files: showing folders"
#define FLAT_FOLDERS_WORDS "Too many folders to search them all: showing folders"
#define FLAT_ENTRIES_WORDS "Too many files on the USB stick to search them all: showing folders"
#define FLAT_UNSEARCHED_WORDS "Some folders not searched"
enum { CELL_FREE=0, CELL_WORKING, CELL_READY };
/* The queue between the controller and the io thread, under io_q_lock. A ticket 0 is "none". */
static struct ub_io_q {
 struct { uint32_t ticket; const struct sub_engine *e; char path[UB_PATH_BYTES]; } probe;   /* queued */
 struct { uint32_t ticket; int rc,keyed; unsigned char key[32]; } probe_done;   /* keyed: key is the file's (file_key) */
 uint32_t probing;    /* the probe the io thread runs (0 none) */
 struct { uint32_t ticket; int kind; char arg[UB_PATH_BYTES]; } list;                       /* queued */
 uint32_t running;   /* the listing the io thread runs (0 none) */
 uint32_t cancel;    /* the controller cancelled the running listing of this ticket */
 /* the one catalogue cell: the io thread writes list in place while WORKING; the controller reads it in place
  * while READY and frees it (the io thread never touches a READY cell) */
 struct { uint32_t state, ticket; int rc; const char *msg; struct ub_catalogue list; } cell;
} ioq;
/* the fields whose start value is not zero: io_q_lock and the io thread's wake (fd -1 until the thread opens
 * it: a post before that is kept by its generation; without a descriptor the thread polls every 10 ms) */
static struct ub_io_start {
 pthread_mutex_t lock;
 struct ub_precision_wake wake;
} ioqs={PTHREAD_MUTEX_INITIALIZER,{-1,0}};
/* the chain of one listing request, one directory per slice */
enum { ST_LIST=1, ST_FLAT, ST_FLAT_FALLBACK, ST_FLAT_ROOT, ST_START_HINT, ST_START_SUB, ST_START_ROOT };
/* What the scans of one chain saw beyond their results: a transient libufs code (a semaphore wait or
 * post, a shared slot's seek: 0xffffd75c, 0xffffd827, 0xffffd75f), a folder close that failed. */
struct pick_scan { uint8_t transient, close_failed; };
/* the running listing, the io thread's alone */
static struct ub_io_ctx {
 uint32_t ticket;int kind,stage,pass,rc;const char *msg;char arg[UB_PATH_BYTES];
 int fd,have_fd,have_first,waiting;struct ub_ufs_media first;struct pick_scan ps;
 unsigned charged;uint64_t deadline,next_attempt;
 /* the flat walk across its slices: the folders still to read, the counts */
 uint32_t head,tail,files,entries,too_long,skipped;
 uint32_t unsearched;   /* a folder deeper than UB_FLAT_DEPTH, or one that did not open, was left out */
 int too_many;          /* why the walk gave up (FLAT_TOO_MANY): TOO_MANY_FILES or TOO_MANY_FOLDERS */
 /* the .txt files of the folder being read, recognised once it is closed (never a file read with a folder open);
  * head: the sniffed bytes and one more, which tells whether they were the whole file */
 struct { uint32_t n,left; struct ub_item it[UB_TXT_SNIFFS]; uint8_t head[UB_ST_SNIFF_BYTES+1u]; } txt;
 char flat_dirs[UB_FLAT_DIRS][UB_PATH_BYTES];
 unsigned char flat_level[UB_FLAT_DIRS];
 uint8_t pick_mediainfo[1024] __attribute__((aligned(8)));   /* UFS_GetMediaInfo's output (unused) */
} io;
#ifdef UB_HOST_TEST
/* tests: AUTO (default) a post runs the io work at once on the posting thread until nothing is runnable (a
 * lock wait slept through the tests' usleep seam), its results taken on the controller's next pass as in the
 * payload; STEPPED the test calls ub_io_step itself; THREADED ub_io_main runs on a test thread */
enum { IO_AUTO=0, IO_STEPPED, IO_THREADED };
static int io_test_mode;
static volatile uint32_t io_test_stop;
static int io_test_no_eventfd;   /* IO9: the thread runs without its eventfd (the clamped poll) */
static void (*ub_io_test_seam)(int where,const char *path);   /* 1 a probe starts, 2 a slice holds the lock */
#define IO_SEAM(w,p) do{if(ub_io_test_seam)ub_io_test_seam(w,p);}while(0)
#else
#define IO_SEAM(w,p) do{}while(0)
#endif
static void io_lock(void){pthread_mutex_lock(&ioqs.lock);}
static void io_unlock(void){pthread_mutex_unlock(&ioqs.lock);}
#ifdef UB_HOST_TEST
static void io_run(void);
#endif
/* the io thread looks again (a post, never a call; AUTO tests: the work runs now) */
static void io_kick(void){
 ub_precision_wake_signal(&ioqs.wake);
#ifdef UB_HOST_TEST
 if(io_test_mode==IO_AUTO)io_run();
#endif
}
/* Display order: folders before files, then names without case. */
static int item_before(const struct ub_item *a,const struct ub_item *b) {
 return a->kind>b->kind || (a->kind==b->kind && name_compare(a->name,b->name)<0);
}
/* items[0..pinned) stay where they are (the synthetic ".." row): names such as
 * "!Folder" sort before "..", and the limit must never drop the parent. */
static void sort_items(struct ub_catalogue *list,uint32_t pinned) {
 uint32_t i,j;struct ub_item temp;
 for(i=pinned+1;i<list->count;i++)for(j=i;j>pinned;j--) {
  struct ub_item *a=&list->items[j-1],*b=&list->items[j];
  if(!item_before(b,a))break;
  temp=*a;*a=*b;*b=temp;
 }
}
/* A full, sorted list keeps the entries that come first in display order,
 * whatever the directory's own order: an entry sorting before the last one
 * takes its place. Pinned rows are never displaced. */
static void keep_first_items(struct ub_catalogue *list,uint32_t pinned,const struct ub_item *item) {
 uint32_t j=UB_MAX_ITEMS-1;
 if(j<pinned||!item_before(item,&list->items[j]))return;
 while(j>pinned && item_before(item,&list->items[j-1])){list->items[j]=list->items[j-1];j--;}
 list->items[j]=*item;
}
#ifdef UB_HOST_TEST
const char *ub_picker_root="";             /* tests: the root of /sys/block */
#define PICK_ROOT ub_picker_root
#else
#define PICK_ROOT ""
#endif
#define PICK_SKIPS 16u                     /* 0xffffd88b entries skipped per folder (stock libufs) */
static int pick_transient(int rc){return rc==(int)0xffffd75cu||rc==(int)0xffffd827u||rc==(int)0xffffd75fu;}
static void pick_saw(struct pick_scan *ps,int rc,int closed){
 if(!ps)return;
 if(closed)ps->close_failed=1;
 if(rc&&!closed&&pick_transient(rc))ps->transient=1;
}
static void txt_begin(void){io.txt.n=io.txt.left=0;}
/* a .txt of the folder (its full path): kept for after the folder, or left out past UB_TXT_SNIFFS */
static void txt_keep(const char *name,const char *full){
 if(io.txt.n==UB_TXT_SNIFFS){io.txt.left=1;return;}
 zero(&io.txt.it[io.txt.n],sizeof io.txt.it[io.txt.n]);io.txt.it[io.txt.n].kind=UB_KIND_FILE;
 copy_label(io.txt.it[io.txt.n].name,name,UB_NAME_BYTES);copy(io.txt.it[io.txt.n].path,full,UB_PATH_BYTES);io.txt.n++;
}
/* A .txt's verdict from its first UB_ST_SNIFF_BYTES (ub_st_sniff, the recogniser TEXT applies to the whole file; the
 * byte after them says whether they were all of it): TXT_MATCH SRT or TMPlayer, TXT_OTHER neither, TXT_IO not known
 * (it did not open or read, or its close failed). Every code goes to the listing's record (pick_saw), which
 * chain_slice reduces: a passing code restarts the listing once, a failed close ends it; the caller leaves the
 * file out and says so. */
enum { TXT_OTHER=0, TXT_MATCH, TXT_IO };
static int txt_recognised(const char *path,struct pick_scan *ps){
 uint32_t h=0;uint64_t got=0;int rc,closed;
 if((rc=io_file_open(path,&h))!=0){pick_saw(ps,rc,0);return TXT_IO;}
 rc=io_file_read(h,io.txt.head,sizeof io.txt.head,&got);
 closed=io_file_close(h);
 pick_saw(ps,rc,closed);
 if(rc||closed||got>sizeof io.txt.head)return TXT_IO;
 return ub_st_sniff(io.txt.head,(uint32_t)got,got<=UB_ST_SNIFF_BYTES)!=UB_ST_FORMAT_NONE?TXT_MATCH:TXT_OTHER;
}
/* The entries neither view shows nor walks, in any folder: '.' files and folders (an older Helper's
 * .ub820_fallback*.srt among them) and System Volume Information; and in its own parent Helper's fonts folder
 * (UB_ST_BUNDLED_FONT_DIR, any case: FAT matches names so), which never holds subtitles. dir: a valid_path. */
static int pick_hidden(const char *dir,const char *name){
 static const char own[]="/mnt/usb/" UB_ST_BUNDLED_FONT_DIR;
 unsigned long i,n=length(dir,UB_PATH_BYTES);
 if(name[0]=='.'||equal(name,"System Volume Information"))return 1;
 for(i=0;i<n;i++)if(lower((unsigned char)dir[i])!=lower((unsigned char)own[i]))return 0;   /* stops at own's NUL */
 return own[n]=='/'&&!name_compare(name,own+n+1);
}
/* Does not read controller/native state. UFS may block on slow media. */
/* one entry into a folder's listing: past UB_MAX_ITEMS the first ones by the listing's order are kept */
static void scan_add(struct ub_catalogue *list,const struct ub_item *item,uint32_t pinned,uint32_t *limited,uint32_t *sorted){
 if(list->count==UB_MAX_ITEMS){
  *limited=1;
  if(!*sorted){sort_items(list,pinned);*sorted=1;}
  keep_first_items(list,pinned,item);return;
 }
 list->items[list->count++]=*item;
}
/* One folder into the catalogue cell (one slice; the lock, the bracket and the publication are list_unit's and the controller's). */
static int scan_catalogue(const char *path,struct ub_catalogue *list,struct pick_scan *ps) {
 uint32_t handle=0,n=0,limited=0,too_long=0,sorted=0,pinned=0,skips=0;int rc=0,closed;void *result;
 unsigned char record[0x120];char full[UB_PATH_BYTES],parent[UB_PATH_BYTES];struct ub_item item;
 zero(list,sizeof(*list));txt_begin();
 if(!valid_path(path)){copy(list->message,"Invalid USB directory",sizeof(list->message));return UB_BAD_PATH;}
 zero(list->items,sizeof(list->items));list->count=0;
 copy(list->dir,path,sizeof(list->dir));
 if((rc=UFS_OpenDir(path,&handle))!=0){pick_saw(ps,rc,0);copy(list->message,"Cannot open USB directory",sizeof(list->message));return UB_IO_ERROR;}
 if(!equal(path,"/mnt/usb")) {
  unsigned long k=length(path,UB_PATH_BYTES);
  copy(parent,path,sizeof(parent));while(k>8 && parent[k-1]!='/')k--;
  parent[k>8?k-1:8]=0;
  list->items[0].kind=UB_KIND_DIR;copy(list->items[0].name,"..",UB_NAME_BYTES);
  copy(list->items[0].path,parent,UB_PATH_BYTES);list->count=pinned=1;
 }
 for(n=0;n<8192;n++) {
  char *name=(char *)record+11;uint32_t kind;
  zero(record,sizeof(record));result=0;
  rc=UFS_ReadDir(handle,record,&result);
  if(rc==(int)0xffffd88bu&&skips<PICK_SKIPS){skips++;rc=0;continue;}   /* a child past the path limit: a single reader moves on */
  if(rc || !result)break;
  if(!valid_name(name,sizeof(record)-11)||pick_hidden(path,name))continue;   /* as in the flat view */
  kind=record[10]==4?UB_KIND_DIR:(record[10]==8 && (text_name(name)||ub_engines.sup_name(name))?UB_KIND_FILE:0);
  if(!kind)continue;
  if(!join(full,path,name)){too_long=1;continue;}
  if(kind==UB_KIND_FILE&&txt_name(name)){txt_keep(name,full);continue;}   /* read once the folder is closed */
  zero(&item,sizeof item);item.kind=kind;
  copy_label(item.name,name,UB_NAME_BYTES);copy(item.path,full,UB_PATH_BYTES);
  scan_add(list,&item,pinned,&limited,&sorted);
 }
 closed=UFS_CloseDir(handle);
 pick_saw(ps,rc,closed);
 if(rc||closed){zero(list->items,sizeof(list->items));list->count=0;copy(list->message,"USB directory read failed",sizeof(list->message));return UB_IO_ERROR;}
 if(io.txt.n&&(rc=io_file_init())!=0){pick_saw(ps,rc,0);skips=1;}   /* as each probe before its open; none read: said */
 else for(uint32_t t=0;t<io.txt.n;t++){
  int v=txt_recognised(io.txt.it[t].path,ps);
  if(ps&&ps->close_failed)break;   /* the listing ends (chain_slice): no other file is opened */
  if(v==TXT_MATCH)scan_add(list,&io.txt.it[t],pinned,&limited,&sorted);
  else if(v==TXT_IO)skips=1;   /* not known: left out, said */
 }
 if(io.txt.left)skips=1;
 if(n==8192)limited=1;
 sort_items(list,pinned);
 copy(list->message,limited?"Folder limited to its first 64 entries; use subfolders":
      too_long?"Some entries skipped: path too long":skips?"Some entries skipped":"Choose a subtitle file",sizeof(list->message));
 return limited||too_long||skips?UB_LIMIT:UB_OK;
}
/* the flat view's order */
static int path_compare(const char *a,const char *b) {
 while(*a && *a==*b){a++;b++;}
 return (int)(unsigned char)*a-(int)(unsigned char)*b;
}
/* Files only: by name without ASCII case, then by the whole path. */
static int flat_before(const struct ub_item *a,const struct ub_item *b) {
 int c=name_compare(a->name,b->name);
 return c<0 || (c==0 && path_compare(a->path,b->path)<0);
}
/* The flat walk (UB_OP_LIST_FLAT): every subtitle file on the stick, found breadth-first in /mnt/usb and folders
 * up to UB_FLAT_DEPTH below it, one folder per slice; the folders still to read wait in io.flat_dirs and the
 * list grows in place. Bounded so that a large stick costs at most about as much as a few full folder
 * listings: more than UB_MAX_ITEMS files, UB_FLAT_DIRS folders or UB_FLAT_ENTRIES entries in all ends it
 * (FLAT_TOO_MANY) and the menu gets the folder listing instead. */
static void flat_begin(struct ub_catalogue *list){
 zero(list,sizeof(*list));copy(list->dir,"/mnt/usb",sizeof(list->dir));list->kind=UB_LIST_FLAT;
 io.head=0;io.tail=1;io.files=io.entries=io.too_long=io.skipped=io.unsearched=0;io.too_many=0;
 copy(io.flat_dirs[0],"/mnt/usb",UB_PATH_BYTES);io.flat_level[0]=0;
}
/* one folder of the walk: FLAT_MORE, FLAT_TOO_MANY, or the walk's result (sorted, its message) */
static int flat_folder(struct ub_catalogue *list,struct pick_scan *ps){
 unsigned char record[0x120];char full[UB_PATH_BYTES];struct ub_item item;uint32_t i,j;
 if(io.head<io.tail){
  const char *dir=io.flat_dirs[io.head];unsigned level=io.flat_level[io.head];uint32_t handle=0,skips=0;int rc=0,closed;void *result;
  io.head++;txt_begin();
  if((rc=UFS_OpenDir(dir,&handle))!=0) {
   pick_saw(ps,rc,0);
   if(!level){copy(list->message,"Cannot open USB directory",sizeof(list->message));return UB_IO_ERROR;}
   io.unsearched=1;   /* an unreadable folder below the root is left out, and said */
   return io.head<io.tail?FLAT_MORE:flat_folder(list,ps);
  }
  for(;;) {
   char *name=(char *)record+11;
   zero(record,sizeof(record));result=0;
   rc=UFS_ReadDir(handle,record,&result);
   if(rc==(int)0xffffd88bu&&skips<PICK_SKIPS){skips++;io.skipped=1;rc=0;continue;}   /* a single reader moves on */
   if(rc || !result)break;
   if(++io.entries>UB_FLAT_ENTRIES){pick_saw(ps,0,UFS_CloseDir(handle));io.too_many=TOO_MANY_ENTRIES;return FLAT_TOO_MANY;}
   if(!valid_name(name,sizeof(record)-11) || pick_hidden(dir,name))continue;
   if(record[10]==4) {
    if(level>=UB_FLAT_DEPTH){io.unsearched=1;continue;}
    if(io.tail==UB_FLAT_DIRS){pick_saw(ps,0,UFS_CloseDir(handle));io.too_many=TOO_MANY_FOLDERS;return FLAT_TOO_MANY;}
    if(join(io.flat_dirs[io.tail],dir,name)){io.flat_level[io.tail]=(unsigned char)(level+1);io.tail++;}
    else io.too_long=1;
    continue;
   }
   /* the same files as the folder listing: .srt, PGS .sup and a recognised .txt (read once the folder is closed) */
   if(record[10]!=8 || !(text_name(name)||ub_engines.sup_name(name)))continue;
   if(!join(full,dir,name)){io.too_long=1;continue;}
   if(txt_name(name)){txt_keep(name,full);continue;}
   if(io.files==UB_MAX_ITEMS){pick_saw(ps,0,UFS_CloseDir(handle));io.too_many=TOO_MANY_FILES;return FLAT_TOO_MANY;}
   zero(&item,sizeof item);item.kind=UB_KIND_FILE;
   copy_label(item.name,name,UB_NAME_BYTES);copy(item.path,full,UB_PATH_BYTES);
   list->items[io.files++]=item;
  }
  closed=UFS_CloseDir(handle);
  pick_saw(ps,rc,closed);
  if(rc||closed){zero(list->items,sizeof(list->items));copy(list->message,"USB directory read failed",sizeof(list->message));return UB_IO_ERROR;}
  if(io.txt.n&&(rc=io_file_init())!=0){pick_saw(ps,rc,0);io.skipped=1;}   /* as each probe before its open; none read: said */
  else for(uint32_t t=0;t<io.txt.n;t++){
   int v=txt_recognised(io.txt.it[t].path,ps);
   if(ps&&ps->close_failed)break;   /* the listing ends (chain_slice): no other file is opened */
   if(v==TXT_IO){io.skipped=1;continue;}   /* not known: left out, said */
   if(v!=TXT_MATCH)continue;
   if(io.files==UB_MAX_ITEMS){io.too_many=TOO_MANY_FILES;return FLAT_TOO_MANY;}
   list->items[io.files++]=io.txt.it[t];
  }
  if(io.txt.left)io.skipped=1;
  if(io.head<io.tail)return FLAT_MORE;
 }
 for(i=1;i<io.files;i++)for(j=i;j>0 && flat_before(&list->items[j],&list->items[j-1]);j--) {
  item=list->items[j];list->items[j]=list->items[j-1];list->items[j-1]=item;
 }
 list->count=io.files;
 copy(list->message,io.too_long?"Some entries skipped: path too long":io.skipped?"Some entries skipped":io.unsearched?FLAT_UNSEARCHED_WORDS:
      io.files?"All subtitle files on the USB stick":"No subtitle files on the USB stick",sizeof(list->message));
 return io.too_long||io.skipped||io.unsearched?UB_LIMIT:UB_OK;
}
/* The attachment: exactly one readable sd disk in sysfs, and the vendor's /mnt/usb mounted. */
static int pick_attached(struct ub_ufs_media *m) {
 return ub_ident_sysfs(PICK_ROOT,m)==UB_IDENT_READABLE&&UFS_GetMediaInfo("/mnt/usb",io.pick_mediainfo)==0;
}
/* The folder fallback's line (bdplay's words alone): why one list could not hold the stick, then
 * the folder's own line when that listing is itself partial (it stays UB_LIMIT); written into the cell's list and
 * published with it (io.msg). */
static void fallback_said(struct ub_catalogue *out,int rc){
 char own[sizeof out->message];unsigned long k;
 copy(own,out->message,sizeof own);
 copy(out->message,io.too_many==TOO_MANY_FILES?FLAT_FILES_WORDS:io.too_many==TOO_MANY_ENTRIES?FLAT_ENTRIES_WORDS:FLAT_FOLDERS_WORDS,sizeof out->message);
 if(rc==UB_LIMIT){
  k=length(out->message,sizeof out->message);copy(out->message+k,"; ",sizeof out->message-k);
  k=length(out->message,sizeof out->message);copy(out->message+k,own,sizeof out->message-k);
 }
 io.msg=out->message;out->kind=UB_LIST_FALLBACK;
}
static int chain_first(void){return io.kind==PICK_LIST?ST_LIST:io.kind==PICK_FLAT?ST_FLAT:io.arg[0]?ST_START_HINT:ST_START_SUB;}
/* One directory of the request's chain into the catalogue cell: 1 when the chain ended (io.rc,
 * io.msg), 0 when a slice of it is left. A failed folder close ends the request (no slice and no restart
 * after it); a transient code with every folder closed cleanly restarts the chain once from its first
 * slice. */
static int chain_slice(struct ub_catalogue *out){
 int rc,more=0;
 switch(io.stage){
 case ST_LIST:rc=scan_catalogue(io.arg,out,&io.ps);break;
 case ST_FLAT:
  if(!io.head&&!io.tail)flat_begin(out);
  rc=flat_folder(out,&io.ps);
  if(rc==FLAT_MORE){more=1;break;}
  if(rc==FLAT_TOO_MANY){io.stage=ST_FLAT_FALLBACK;more=1;}
  break;
 case ST_FLAT_FALLBACK:                       /* arg: the folder shown when one list cannot hold them */
  rc=scan_catalogue(io.arg,out,&io.ps);
  if((rc==UB_IO_ERROR||rc==UB_BAD_PATH)&&!equal(io.arg,"/mnt/usb")){io.stage=ST_FLAT_ROOT;more=1;}
  else if(rc==UB_OK||rc==UB_LIMIT)fallback_said(out,rc);
  break;
 case ST_FLAT_ROOT:
  rc=scan_catalogue("/mnt/usb",out,&io.ps);
  if(rc==UB_OK||rc==UB_LIMIT)fallback_said(out,rc);
  break;
 case ST_START_HINT:                          /* the helper's start folder, else sub/, else the stick's root */
  rc=scan_catalogue(io.arg,out,&io.ps);
  if(rc!=UB_OK&&rc!=UB_LIMIT){io.stage=ST_START_SUB;more=1;}
  break;
 case ST_START_SUB:
  rc=scan_catalogue("/mnt/usb/sub",out,&io.ps);
  if(rc==UB_IO_ERROR){io.stage=ST_START_ROOT;more=1;}
  break;
 default:rc=scan_catalogue("/mnt/usb",out,&io.ps);break;
 }
 if(io.ps.close_failed){   /* an error publishes an empty list with its own line, whatever the slice had built */
  zero(out->items,sizeof out->items);out->count=0;out->kind=UB_LIST_FOLDER;io.msg=0;
  copy(out->message,"USB read failed",sizeof out->message);io.rc=UB_IO_ERROR;return 1;
 }
 if(more)return 0;
 io.rc=rc;
 if(io.ps.transient&&!io.pass){   /* once more from scratch: a fresh list, new holds, the same first identity */
  io.pass=1;io.ps=(struct pick_scan){0,0};io.stage=chain_first();io.head=io.tail=0;io.msg=0;
  return 0;
 }
 return 1;
}
/* One lock attempt and, when the lock is had, one slice under it: K0 (attached, the request's first identity),
 * one directory, K1 (the same identity, still mounted), LOCK_UN. 1 when the request ended (io.rc), 0 when it
 * goes on (another slice, or the next attempt UB_IO_ATTEMPT_MS later: io.waiting). Busy attempts are charged
 * only as attempts (UB_IO_ATTEMPT_MS each, LIST and LIST_FLAT); a probe run between them is never charged.
 * START ends busy UB_FIRST_PENDING_MS after its first attempt. */
static int list_unit(void){
 struct ub_ufs_media m;uint64_t now=0;int ended;
 (void)ub_payload_now_ms(&now);
 if(!io.have_fd){
  io.fd=open(UB_UFS_LOCK_PATH,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);   /* never created: the store makes it */
  if(io.fd<0){io.rc=PICK_NO_LOCK;return 1;}
  io.have_fd=1;
  if(io.kind==PICK_START)io.deadline=now+UB_FIRST_PENDING_MS;
 }
 if(io.kind==PICK_START&&(int64_t)(now-io.deadline)>=0){io.waiting=0;io.rc=PICK_BUSY;return 1;}   /* its deadline, before any attempt
                                                         * (a probe can have run past it) */
 if(flock(io.fd,LOCK_SH|LOCK_NB)){   /* a store job holds it */
  if(io.kind==PICK_START?(int64_t)(now-io.deadline)>=0:io.charged>=UB_PICK_BUDGET_MS){io.waiting=0;io.rc=PICK_BUSY;return 1;}
  if(io.kind!=PICK_START)io.charged+=UB_IO_ATTEMPT_MS;
  io.waiting=1;io.next_attempt=now+UB_IO_ATTEMPT_MS;return 0;
 }
 io.waiting=0;
 if(!pick_attached(&m)){io.rc=io.have_first?PICK_CHANGED:PICK_NO_STICK;ended=1;}
 else if(io.have_first&&!ub_ident_sysfs_same(&io.first,&m)){io.rc=PICK_CHANGED;ended=1;}   /* another stick since the first slice */
 else{
  if(!io.have_first){io.first=m;io.have_first=1;}
  IO_SEAM(2,io.arg);
  ended=chain_slice(&ioq.cell.list);   /* the cell is WORKING: the io thread's alone */
  if(!pick_attached(&m)||!ub_ident_sysfs_same(&io.first,&m)){io.rc=PICK_CHANGED;ended=1;}   /* a scan of another stick: discarded */
 }
 (void)flock(io.fd,LOCK_UN);
 return ended;
}
/* the running listing ends; its lock descriptor closed (every exit: a result, an error, a cancel) */
static void list_close(void){if(io.have_fd){close(io.fd);io.have_fd=0;}}
static void list_reset(void){
 list_close();
 io.ticket=0;io.kind=io.stage=io.pass=io.rc=0;io.msg=0;io.arg[0]=0;io.have_first=io.waiting=0;
 io.ps=(struct pick_scan){0,0};io.charged=0;io.deadline=io.next_attempt=0;io.head=io.tail=0;
}
/* under io_q_lock: the running listing was cancelled or superseded */
static int list_cancelled_locked(void){
 return io.ticket&&(ioq.cancel==io.ticket||(ioq.list.ticket&&ioq.list.ticket!=io.ticket));
}
enum { STEP_IDLE=0, STEP_PROBE, STEP_SLICE, STEP_RETIRE, STEP_START };
static int io_step_what(int *wait_ms){
 uint32_t pt=0;const struct sub_engine *pe=0;char path[UB_PATH_BYTES];int what=STEP_IDLE,rc;uint64_t now=0;
 *wait_ms=-1;
 io_lock();
 if(list_cancelled_locked()){   /* retired before anything else: its hold is not held, its descriptor closed below */
  if(ioq.cell.state==CELL_WORKING&&ioq.cell.ticket==io.ticket)ioq.cell.state=CELL_FREE;
  if(ioq.cancel==io.ticket)ioq.cancel=0;
  ioq.running=0;what=STEP_RETIRE;
 }else if(ioq.probe.ticket){
  pt=ioq.probe.ticket;pe=ioq.probe.e;copy(path,ioq.probe.path,sizeof path);ioq.probe.ticket=0;ioq.probing=pt;what=STEP_PROBE;
 }else if(io.ticket){
  (void)ub_payload_now_ms(&now);
  if(io.waiting&&(int64_t)(now-io.next_attempt)<0)*wait_ms=(int)(io.next_attempt-now);
  else what=STEP_SLICE;
 }else if(ioq.list.ticket&&ioq.cell.state==CELL_FREE){
  list_reset();
  io.ticket=ioq.list.ticket;io.kind=ioq.list.kind;copy(io.arg,ioq.list.arg,sizeof io.arg);io.stage=chain_first();
  ioq.list.ticket=0;ioq.running=io.ticket;ioq.cancel=0;
  ioq.cell.state=CELL_WORKING;ioq.cell.ticket=io.ticket;
  zero(&ioq.cell.list,sizeof ioq.cell.list);copy(ioq.cell.list.dir,io.kind==PICK_FLAT?"/mnt/usb":io.arg,sizeof ioq.cell.list.dir);
  what=STEP_START;
 }
 io_unlock();
 switch(what){
 case STEP_RETIRE:list_reset();return what;
 case STEP_PROBE:
  IO_SEAM(1,path);
  rc=pe->probe(path);   /* UFS_Init, open, one cache fill, close (pgs_mode.h, text_mode.h) */
  /* an engine with an encoding chooser: the file's key (SHA-256 of its bytes) for the controller's STORE_GET
   * (its stored encoding), read once more whole, off the controller's thread */
  {unsigned char key[32];int keyed=!rc&&pe->file_key&&!pe->file_key(path,key);
   io_lock();ioq.probe_done.ticket=pt;ioq.probe_done.rc=rc;ioq.probe_done.keyed=keyed;if(keyed)memcpy(ioq.probe_done.key,key,32);ioq.probing=0;io_unlock();}
  ub_ctl_wake();
  return what;
 case STEP_START:case STEP_SLICE:
  if(!list_unit())return what;
  io_lock();
  if(list_cancelled_locked()){   /* cancelled while its last slice ran: no READY */
   if(ioq.cell.state==CELL_WORKING&&ioq.cell.ticket==io.ticket)ioq.cell.state=CELL_FREE;
   if(ioq.cancel==io.ticket)ioq.cancel=0;
  }else{ioq.cell.state=CELL_READY;ioq.cell.rc=io.rc;ioq.cell.msg=io.msg;}
  ioq.running=0;
  io_unlock();
  list_reset();
  ub_ctl_wake();
  return what;
 }
 return STEP_IDLE;
}
int ub_io_step(int *wait_ms){return io_step_what(wait_ms)!=STEP_IDLE;}
/* the io thread's sleep: on its wake until the listing's next lock attempt (or none); every 10 ms without
 * a descriptor */
static void io_sleep(int wait_ms){
 int fd=ub_precision_wake_fd(&ioqs.wake);
 if(fd<0){usleep((useconds_t)((wait_ms<0||wait_ms>(int)UB_IO_ATTEMPT_MS?(int)UB_IO_ATTEMPT_MS:wait_ms)*1000));return;}
 {struct pollfd p={fd,POLLIN,0};(void)poll(&p,1,wait_ms);}
}
/* The io thread: the wake read to zero, then every runnable unit, then a sleep unless a
 * post came meanwhile (the generation changed: a post after the read leaves the eventfd readable too). */
void *ub_io_main(void *unused){
 int wait_ms=-1;(void)unused;
#ifdef UB_HOST_TEST
 if(!io_test_no_eventfd)
#endif
 ub_precision_wake_init(&ioqs.wake);
 for(;;){
  uint32_t g=ub_precision_wake_generation(&ioqs.wake);
  ub_precision_wake_drain(&ioqs.wake);
  while(ub_io_step(&wait_ms)){}
#ifdef UB_HOST_TEST
  if(__atomic_load_n(&io_test_stop,__ATOMIC_ACQUIRE))break;
#endif
  if(ub_precision_wake_generation(&ioqs.wake)!=g)continue;
  io_sleep(wait_ms);
 }
 return 0;
}
#ifdef UB_HOST_TEST
/* AUTO tests: every runnable unit now, a lock wait slept through (the tests' usleep seam) */
static void io_run(void){
 int wait_ms;
 for(;;){
  if(ub_io_step(&wait_ms))continue;
  if(wait_ms<0)return;
  usleep((useconds_t)wait_ms*1000u);
 }
}
#endif
/* ---- the controller's side ---- */
void ub_io_probe(uint32_t ticket,const struct sub_engine *e,const char *path){
 io_lock();ioq.probe.ticket=ticket;ioq.probe.e=e;copy(ioq.probe.path,path,sizeof ioq.probe.path);io_unlock();
 io_kick();
}
void ub_io_probe_clear(uint32_t ticket){io_lock();if(ioq.probe.ticket==ticket)ioq.probe.ticket=0;io_unlock();}
int ub_io_take_probe(uint32_t *ticket,int *rc,unsigned char key[32],int *keyed){
 int got=0;
 io_lock();
 if(ioq.probe_done.ticket){
  *ticket=ioq.probe_done.ticket;*rc=ioq.probe_done.rc;*keyed=ioq.probe_done.keyed;if(*keyed)memcpy(key,ioq.probe_done.key,32);
  ioq.probe_done.ticket=0;got=1;
 }
 io_unlock();
 return got;
}
void ub_io_list(uint32_t ticket,int kind,const char *arg){
 io_lock();
 ioq.list.ticket=ticket;ioq.list.kind=kind;copy(ioq.list.arg,arg,sizeof ioq.list.arg);
 if(ioq.running)ioq.cancel=ioq.running;                    /* superseded: retired at its next slice */
 if(ioq.cell.state==CELL_READY)ioq.cell.state=CELL_FREE;   /* a result nobody took is stale now */
 io_unlock();
 io_kick();
}
void ub_io_list_cancel(uint32_t ticket){
 io_lock();
 if(ioq.list.ticket==ticket)ioq.list.ticket=0;
 if(ioq.running==ticket)ioq.cancel=ticket;
 if(ioq.cell.state==CELL_READY&&ioq.cell.ticket==ticket)ioq.cell.state=CELL_FREE;
 io_unlock();
 io_kick();
}
int ub_io_take_list(uint32_t *ticket,int *rc,const char **msg,const struct ub_catalogue **list){
 int got=0;
 io_lock();
 if(ioq.cell.state==CELL_READY){*ticket=ioq.cell.ticket;*rc=ioq.cell.rc;*msg=ioq.cell.msg;*list=&ioq.cell.list;got=1;}
 io_unlock();
 return got;
}
void ub_io_list_done(void){
 io_lock();if(ioq.cell.state==CELL_READY)ioq.cell.state=CELL_FREE;io_unlock();
 io_kick();   /* a listing parked behind the cell starts */
}
#ifdef UB_HOST_TEST
/* tests: the whole flat walk at once (its slices back to back, no lock, no bracket) */
static int scan_flat(struct ub_catalogue *list,struct pick_scan *ps){
 int rc;io.head=io.tail=0;flat_begin(list);
 do rc=flat_folder(list,ps);while(rc==FLAT_MORE);
 return rc;
}
/* the tests' io thread: the test creates it on ub_io_main after ub_test_io_mode(IO_THREADED) and records it here;
 * ub_test_io_thread_stop (and ub_test_reset) stop and join it */
static pthread_t io_test_thread;static int io_test_thread_on;
void ub_test_io_mode(int mode) UB_BD_LOCAL;
void ub_test_io_mode(int mode){io_test_mode=mode;__atomic_store_n(&io_test_stop,0,__ATOMIC_RELEASE);}
void ub_test_io_thread(pthread_t t) UB_BD_LOCAL;
void ub_test_io_thread(pthread_t t){io_test_thread=t;io_test_thread_on=1;}
void ub_test_io_thread_stop(void) UB_BD_LOCAL;
void ub_test_io_thread_stop(void){
 if(!io_test_thread_on)return;
 __atomic_store_n(&io_test_stop,1,__ATOMIC_RELEASE);ub_precision_wake_signal(&ioqs.wake);
 pthread_join(io_test_thread,0);io_test_thread_on=0;__atomic_store_n(&io_test_stop,0,__ATOMIC_RELEASE);
}
/* every test starts from the io unit's initial state: its thread joined, the running listing's descriptor
 * closed, the queue, the cell and the wake as at start */
void ub_io_test_reset(void) UB_BD_LOCAL;
void ub_io_test_reset(void){
 ub_test_io_thread_stop();
 list_close();
 if(ioqs.wake.fd>=0)close(ioqs.wake.fd);
 io=(struct ub_io_ctx){0};ioq=(struct ub_io_q){0};
 ioqs=(struct ub_io_start){PTHREAD_MUTEX_INITIALIZER,{-1,0}};
 io_test_mode=IO_AUTO;ub_io_test_seam=0;io_test_no_eventfd=0;
}
#endif
