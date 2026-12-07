/* UB_SUB_Q_LIST_FLAT: every subtitle file of the stick in one list, from the real
 * backend walk over a fake UFS tree. Depth, hidden names, sort, limits, the
 * fallback to one folder above 64 files, and the request checks. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* The tree: "path/" is a folder, anything else a file. */
#define TREE_MAX 4200
static char tree[TREE_MAX][UB_PATH_BYTES];static unsigned tree_n;
static unsigned open_dirs,max_open,opened,fail_open,fail_root,fonts_opened;
static char reading[8][UB_PATH_BYTES];static unsigned cursor[8];
static void add(const char *path){assert(tree_n<TREE_MAX);snprintf(tree[tree_n++],UB_PATH_BYTES,"%s",path);}
int UFS_OpenDir(const char *path,uint32_t *handle){
 unsigned h;
 if(fail_open&&strstr(path,"Broken"))return -1;
 if(fail_root&&!strcmp(path,"/mnt/usb"))return -1;
 if(!strcasecmp(path,"/mnt/usb/" UB_ST_BUNDLED_FONT_DIR))fonts_opened++;   /* Helper's fonts folder, any case */
 {/* only folders of the tree exist */
  int found=!strcmp(path,"/mnt/usb");char want[UB_PATH_BYTES+1];snprintf(want,sizeof want,"%s/",path);
  for(unsigned i=0;!found&&i<tree_n;i++)found=!strcmp(tree[i],want);
  if(!found)return -1;}
 for(h=0;h<8&&reading[h][0];h++){}
 assert(h<8);snprintf(reading[h],UB_PATH_BYTES,"%s",path);cursor[h]=0;*handle=h+1;
 opened++;if(++open_dirs>max_open)max_open=open_dirs;
 return 0;
}
/* Direct children of the open folder, in tree order (the directory's own). */
int UFS_ReadDir(uint32_t handle,void *record,void **result){
 unsigned char *r=record;const char *dir=reading[handle-1];size_t n=strlen(dir);
 while(cursor[handle-1]<tree_n){
  const char *p=tree[cursor[handle-1]++];size_t l=strlen(p);const char *rest;char name[UB_PATH_BYTES];
  if(strncmp(p,dir,n)||p[n]!='/')continue;
  rest=p+n+1;snprintf(name,sizeof name,"%s",rest);
  int folder=name[strlen(name)-1]=='/';if(folder)name[strlen(name)-1]=0;
  if(strchr(name,'/'))continue;
  (void)l;r[10]=folder?4:8;snprintf((char *)r+11,0x120-11,"%s",name);*result=record;return 0;
 }
 *result=0;return 0;
}
int UFS_CloseDir(uint32_t handle){reading[handle-1][0]=0;open_dirs--;return 0;}
/* A file's bytes (the .txt files the listing reads to recognise them); none: an empty file. Files are opened only
 * with no folder open (the listing reads them after its folder is closed). */
static const char *content[TREE_MAX];static unsigned files_open,file_opens,file_open_in_dir;
/* a file whose open, read or close fails (its name in the path), with this code */
static const char *bad_open,*bad_read,*bad_close;static int bad_rc,init_rc;
static int fake_init(void){return init_rc;}
static int fake_open(const char *path,uint32_t *handle){
 if(open_dirs)file_open_in_dir++;
 if(bad_open&&strstr(path,bad_open))return bad_rc;
 for(unsigned i=0;i<tree_n;i++)if(!strcmp(tree[i],path)){*handle=1000+i;files_open++;file_opens++;return 0;}
 return -1;
}
static int fake_read(uint32_t handle,void *buf,uint64_t n,uint64_t *got){
 const char *c=content[handle-1000];size_t l=c?strlen(c):0;
 if(bad_read&&strstr(tree[handle-1000],bad_read))return bad_rc;
 if(l>n)l=(size_t)n;
 memcpy(buf,c?c:"",l);*got=l;return 0;
}
/* the stock signature, under the gate */
static int fake_open4(const char *path,uint32_t a,uint32_t b,uint32_t *handle){(void)a;(void)b;return fake_open(path,handle);}
static int fake_close(uint32_t handle){files_open--;return bad_close&&strstr(tree[handle-1000],bad_close)?bad_rc:0;}
static void clear(void){tree_n=0;max_open=open_dirs=opened=fonts_opened=0;fail_open=fail_root=0;memset(content,0,sizeof content);files_open=file_opens=file_open_in_dir=0;
 bad_open=bad_read=bad_close=0;bad_rc=-1;init_rc=0;
 ub_bd_ufs_test_file.init=fake_init;ub_bd_ufs_test_file.open=fake_open4;ub_bd_ufs_test_file.read=fake_read;ub_bd_ufs_test_file.close=fake_close;}
static void add_text(const char *path,const char *text){add(path);content[tree_n-1]=text;}
static int has(const struct ub_catalogue *l,const char *path){for(uint32_t i=0;i<l->count;i++)if(!strcmp(l->items[i].path,path))return 1;return 0;}
static int request(unsigned op,const char *path,unsigned seq){
 struct ub_sub_req r;int rc;
 memset(&r,0,sizeof r);r.seq=seq;r.op=op;r.epoch=0;snprintf(r.path,sizeof r.path,"%s",path);
 ub_test_ctl_lock();rc=process(&r,0);ub_test_ctl_unlock();   /* a listing answers when the io result is taken */
 ub_test_ctl_lock();rc=bd.state.result;ub_test_ctl_unlock();return rc;
}
/* a SELECT of path in the playback now (no engine runs here: one that passes the path, engine and listing checks is
 * answered NO_ENGINE, one that does not BAD_PATH) */
/* the CATALOGUE topic as the controller renders it: its listing kind, or -1 when it does not decode */
static int rendered_kind(void){
 uint8_t body[UB_SUB_CAT_BYTES];uint32_t rev=0;uint16_t n;struct ub_sub_cat c;
 ub_test_ctl_lock();n=sv_render(0,UB_SUB_T_CATALOGUE,&rev,body,sizeof body);ub_test_ctl_unlock();
 return n==UB_SUB_CAT_BYTES&&!ub_sub_cat_get(body,n,&c)?(int)c.kind:-1;
}
static int select_file(const char *path,unsigned seq){
 struct ub_sub_req r;int rc;
 memset(&r,0,sizeof r);r.seq=seq;r.op=UB_SUB_SELECT;snprintf(r.path,sizeof r.path,"%s",path);
 ub_test_ctl_lock();r.epoch=bd.state.epoch;rc=process(&r,0);ub_test_ctl_unlock();
 return rc;
}
/* a row of the published listing by its name; a row that is Helper's fonts folder (any case) */
static int row(const char *name){for(uint32_t i=0;i<bd.state.count;i++)if(!strcmp(bd.state.items[i].name,name))return 1;return 0;}
static int fonts_row(void){for(uint32_t i=0;i<bd.state.count;i++)if(!strcasecmp(bd.state.items[i].path,"/mnt/usb/" UB_ST_BUNDLED_FONT_DIR))return 1;return 0;}
/* A stick as Helper ships it plus the user's own: sub/ (named subdir) holds Helper's fonts folder (fontsdir) with its
 * fonts, licences and a .srt someone put there, the user's sub.srt, Films/ and helper-fonts-old/; a folder named
 * helper-fonts elsewhere (the root, Films/) is the user's. */
static void stick_with_fonts(const char *subdir,const char *fontsdir){
 static char p[16][UB_PATH_BYTES];unsigned k=0;
#define P(...) (snprintf(p[k],UB_PATH_BYTES,__VA_ARGS__),p[k++])
 clear();
 add(P("/mnt/usb/%s/",subdir));add(P("/mnt/usb/%s/%s/",subdir,fontsdir));add(P("/mnt/usb/%s/%s/NotoSans-Regular.ttf",subdir,fontsdir));
 add_text(P("/mnt/usb/%s/%s/OFL-NotoSans.txt",subdir,fontsdir),"1\n00:00:01,000 --> 00:00:02,000\nCopyright\n");
 add(P("/mnt/usb/%s/%s/stray.srt",subdir,fontsdir));add(P("/mnt/usb/%s/sub.srt",subdir));add(P("/mnt/usb/%s/modules.cfg",subdir));
 add(P("/mnt/usb/%s/Films/",subdir));add(P("/mnt/usb/%s/Films/Movie.PL.srt",subdir));
 add(P("/mnt/usb/%s/Films/helper-fonts/",subdir));add(P("/mnt/usb/%s/Films/helper-fonts/f.srt",subdir));
 add(P("/mnt/usb/%s/helper-fonts-old/",subdir));add(P("/mnt/usb/%s/helper-fonts-old/o.srt",subdir));
 add("/mnt/usb/helper-fonts/");add("/mnt/usb/helper-fonts/r.srt");add("/mnt/usb/Top.srt");
#undef P
}
/* the cases below report every failing line, then fail the test */
static unsigned tries_failed;
#define TRY(c) do{if(!(c)){printf("  FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);fflush(stdout);tries_failed++;}}while(0)
int main(void){
 picker_world();
 static struct ub_catalogue list;unsigned cases=0;char name[UB_PATH_BYTES];
 struct ub_api bindings={0};
 uint32_t clock_value=1;unsigned char loaded=1;
 bindings.clock=&clock_value;bindings.loaded=&loaded;
 ub_test_bind(&bindings);ub_test_reset();
 /* Storage alignment of the static walk state. */
 assert(((uintptr_t)io.flat_dirs&(_Alignof(char)-1))==0&&sizeof io.flat_dirs[0]==UB_PATH_BYTES&&sizeof io.flat_dirs/sizeof io.flat_dirs[0]==UB_FLAT_DIRS);
 assert(((uintptr_t)&list.items[1]&(_Alignof(struct ub_item)-1))==0&&offsetof(struct ub_item,path)==sizeof(uint32_t)+UB_NAME_BYTES);cases++;
 /* Files at every depth up to UB_FLAT_DEPTH folders; deeper ones, hidden
  * names, System Volume Information and other extensions are left out. */
 clear();
 add("/mnt/usb/Movie.PL.srt");add("/mnt/usb/readme.txt");add("/mnt/usb/Season 1/");add("/mnt/usb/Season 1/ep01.srt");add("/mnt/usb/Season 1/ep02.SRT");
 add("/mnt/usb/Season 2/");add("/mnt/usb/Season 2/ep01.srt");add("/mnt/usb/a/");add("/mnt/usb/a/b/");add("/mnt/usb/a/b/c/");add("/mnt/usb/a/b/c/deep3.srt");
 add("/mnt/usb/a/b/c/d/");add("/mnt/usb/a/b/c/d/deep4.srt");add("/mnt/usb/.Trashes/");add("/mnt/usb/.Trashes/x.srt");add("/mnt/usb/._Movie.PL.srt");
 add("/mnt/usb/System Volume Information/");add("/mnt/usb/System Volume Information/v.srt");add("/mnt/usb/Empty/");
 /* a folder deeper than UB_FLAT_DEPTH is not searched: partial, and said */
 assert(scan_flat(&list,0)==UB_LIMIT&&list.count==5&&!strcmp(list.dir,"/mnt/usb")&&!strcmp(list.message,"Some folders not searched"));
 assert(has(&list,"/mnt/usb/a/b/c/deep3.srt")&&!has(&list,"/mnt/usb/a/b/c/d/deep4.srt")&&!has(&list,"/mnt/usb/.Trashes/x.srt")&&!has(&list,"/mnt/usb/._Movie.PL.srt")&&!has(&list,"/mnt/usb/System Volume Information/v.srt"));
 for(uint32_t i=0;i<list.count;i++)assert(list.items[i].kind==UB_KIND_FILE);
 /* one directory handle at a time, each folder read once */
 assert(max_open==1&&opened==7);cases++;
 /* Sorted by name without ASCII case, equal names by path. */
 assert(!strcmp(list.items[0].name,"deep3.srt")&&!strcmp(list.items[1].path,"/mnt/usb/Season 1/ep01.srt")&&!strcmp(list.items[2].path,"/mnt/usb/Season 2/ep01.srt"));
 assert(!strcmp(list.items[3].name,"ep02.SRT")&&!strcmp(list.items[4].name,"Movie.PL.srt"));cases++;
 /* PGS .sup files are listed like .srt (same rule as the folder listing). */
 clear();add("/mnt/usb/Film.PL.sup");add("/mnt/usb/Film.EN.srt");add("/mnt/usb/Disc/");add("/mnt/usb/Disc/Track.SUP");add("/mnt/usb/note.sub");
 assert(scan_flat(&list,0)==UB_OK&&list.count==3&&has(&list,"/mnt/usb/Film.PL.sup")&&has(&list,"/mnt/usb/Disc/Track.SUP")&&!has(&list,"/mnt/usb/note.sub"));cases++;
 /* Names past UB_NAME_BYTES are cut on a UTF-8 boundary, the path stays whole. */
 clear();strcpy(name,"/mnt/usb/");for(int i=0;i<70;i++)strcat(name,"\xc4\x85");strcat(name,"ab.PL.srt");add(name);
 assert(scan_flat(&list,0)==UB_OK&&list.count==1&&strlen(list.items[0].name)==126&&!strcmp(list.items[0].path,name));cases++;
 /* A folder that cannot be opened below the root is left out; the root itself is an error. */
 clear();fail_open=1;add("/mnt/usb/ok.srt");add("/mnt/usb/Broken/");add("/mnt/usb/Broken/x.srt");
 assert(scan_flat(&list,0)==UB_LIMIT&&list.count==1&&!strcmp(list.message,"Some folders not searched"));
 clear();fail_root=1;add("/mnt/usb/x.srt");assert(scan_flat(&list,0)==UB_IO_ERROR&&open_dirs==0);
 cases++;
 /* Exactly 64 files: one list. 65: FLAT_TOO_MANY, and nothing stays open. */
 clear();for(int i=0;i<64;i++){snprintf(name,sizeof name,"/mnt/usb/S/e%03d.srt",i);add(name);}add("/mnt/usb/S/");
 assert(scan_flat(&list,0)==UB_OK&&list.count==UB_MAX_ITEMS&&!strcmp(list.items[0].name,"e000.srt")&&!strcmp(list.items[63].name,"e063.srt"));
 add("/mnt/usb/e999.srt");assert(scan_flat(&list,0)==FLAT_TOO_MANY&&open_dirs==0);cases++;
 /* More than UB_FLAT_DIRS folders, or UB_FLAT_ENTRIES entries in all: too large to walk. */
 clear();for(unsigned i=0;i<UB_FLAT_DIRS;i++){snprintf(name,sizeof name,"/mnt/usb/d%03u/",i);add(name);}
 assert(scan_flat(&list,0)==FLAT_TOO_MANY&&open_dirs==0);
 /* the request: the fallback names its own reason, never "More than 64 subtitle files" (R15) */
 assert(request(UB_SUB_Q_LIST_FLAT,"/mnt/usb",7)==UB_OK&&!strcmp(bd.state.message,"Too many folders to search them all: showing folders"));
 cases++;
 /* The request: LIST_FLAT answers the flat list (epoch 0 accepted), and with
  * more than 64 files the folder listing of its path instead. */
 clear();add("/mnt/usb/Season 1/");add("/mnt/usb/Season 1/ep01.srt");add("/mnt/usb/top.srt");
 assert(request(UB_SUB_Q_LIST_FLAT,"/mnt/usb/Season 1",1)==UB_OK&&bd.state.count==2&&!strcmp(bd.state.dir,"/mnt/usb")&&ub_receipt_find(&bd.state,1)!=0);
 TRY(rendered_kind()==UB_LIST_FLAT);   /* C.19: the flat list says so */
 assert(!strcmp(bd.state.items[0].name,"ep01.srt")&&listed_file("/mnt/usb/Season 1/ep01.srt"));cases++;
 for(int i=0;i<70;i++){snprintf(name,sizeof name,"/mnt/usb/Season 1/x%03d.srt",i);add(name);}
 assert(request(UB_SUB_Q_LIST_FLAT,"/mnt/usb/Season 1",2)==UB_LIMIT&&!strcmp(bd.state.dir,"/mnt/usb/Season 1")&&bd.state.count==UB_MAX_ITEMS&&!strcmp(bd.state.items[0].name,".."));
 assert(request(UB_SUB_Q_LIST_FLAT,"/mnt/usb/Missing",3)==UB_OK&&!strcmp(bd.state.dir,"/mnt/usb")&&!strcmp(bd.state.message,"More than 64 subtitle files: showing folders"));cases++;
 /* .txt: listed only when ub_st_sniff recognises SRT or TMPlayer content; read after
  * the folder is closed, never with a folder open; in the flat view and a folder's listing alike */
 clear();
 add_text("/mnt/usb/sub.txt","1\r\n00:00:01,000 --> 00:00:02,000\r\nHello\r\n");
 add_text("/mnt/usb/tmp.TXT","0:00:01:Hello|World\n0:00:04:Bye\n");
 add_text("/mnt/usb/readme.txt","This stick holds the films of the family.\n");
 add_text("/mnt/usb/empty.txt",0);add("/mnt/usb/film.srt");
 assert(scan_flat(&list,0)==UB_OK&&list.count==3&&has(&list,"/mnt/usb/sub.txt")&&has(&list,"/mnt/usb/tmp.TXT")&&!has(&list,"/mnt/usb/readme.txt")&&!has(&list,"/mnt/usb/empty.txt"));
 assert(file_opens==4&&!files_open&&!file_open_in_dir);   /* each .txt read once, after its folder closed */
 assert(request(UB_SUB_Q_LIST,"/mnt/usb",9)==UB_OK&&bd.state.count==3&&listed_file("/mnt/usb/sub.txt")&&!listed_file("/mnt/usb/readme.txt"));
 assert(text_name("/mnt/usb/sub.txt")&&text_name("/mnt/usb/x.TxT")&&!text_name("/mnt/usb/x.sub"));   /* TEXT reads a listed .txt */
 cases++;
 /* at most UB_TXT_SNIFFS of them read per folder: the rest are left out and said */
 clear();
 {static char p[UB_TXT_SNIFFS+2][UB_PATH_BYTES];
  for(unsigned i=0;i<UB_TXT_SNIFFS+2;i++){snprintf(p[i],UB_PATH_BYTES,"/mnt/usb/t%02u.txt",i);add_text(p[i],"0:00:01:Hi\n");}}
 assert(scan_flat(&list,0)==UB_LIMIT&&list.count==UB_TXT_SNIFFS&&file_opens==UB_TXT_SNIFFS&&!strcmp(list.message,"Some entries skipped"));
 cases++;
 /* a .txt that cannot be read is not "not recognised": the listing is partial (said), a passing code
  * restarts it once, a failed close ends it (as a folder's) */
 {struct pick_scan ps={0,0};
  clear();add_text("/mnt/usb/only.txt","0:00:01:Hello\n");bad_read="only.txt";
  TRY(scan_flat(&list,&ps)==UB_LIMIT&&list.count==0&&strcmp(list.message,"No subtitle files on the USB stick"));
  TRY(scan_catalogue("/mnt/usb",&list,&ps)==UB_LIMIT&&list.count==0&&!files_open);
  clear();add_text("/mnt/usb/only.txt","0:00:01:Hello\n");bad_open="only.txt";
  TRY(scan_flat(&list,&ps)==UB_LIMIT&&list.count==0);
  clear();add_text("/mnt/usb/t.txt","0:00:01:Hello\n");add("/mnt/usb/a.srt");bad_open="t.txt";bad_rc=(int)0xffffd75cu;ps=(struct pick_scan){0,0};
  TRY(scan_flat(&list,&ps)==UB_LIMIT&&ps.transient&&!ps.close_failed);
  clear();add_text("/mnt/usb/good.txt","0:00:01:Hello\n");add("/mnt/usb/a.srt");bad_close="good.txt";
  TRY(request(UB_SUB_Q_LIST_FLAT,"/mnt/usb",20)==UB_IO_ERROR&&!files_open);
  /* the error publishes an empty list, a folder's, with an error line, never what was built */
  TRY(!bd.state.count&&strstr(bd.state.cat_message,"failed")&&rendered_kind()==UB_LIST_FOLDER);
  TRY(request(UB_SUB_Q_LIST,"/mnt/usb",21)==UB_IO_ERROR&&!files_open);
  TRY(!bd.state.count&&strstr(bd.state.cat_message,"failed"));
  /* and no other .txt is opened once a close failed */
  clear();add_text("/mnt/usb/a.txt","0:00:01:Hello");add_text("/mnt/usb/b.txt","0:00:01:Hello");bad_close="a.txt";
  TRY(request(UB_SUB_Q_LIST_FLAT,"/mnt/usb",27)==UB_IO_ERROR&&file_opens==1&&!files_open);
  clear();add_text("/mnt/usb/a.txt","0:00:01:Hello");add_text("/mnt/usb/b.txt","0:00:01:Hello");bad_close="a.txt";
  TRY(request(UB_SUB_Q_LIST,"/mnt/usb",28)==UB_IO_ERROR&&file_opens==1&&!files_open);
  /* UFS_Init refused: no .txt is read, the listing says so (init's result is not discarded) */
  clear();add_text("/mnt/usb/good.txt","0:00:01:Hello");add("/mnt/usb/a.srt");init_rc=-1;
  TRY(scan_flat(&list,0)==UB_LIMIT&&list.count==1&&!file_opens);
  TRY(scan_catalogue("/mnt/usb",&list,0)==UB_LIMIT&&list.count==1&&!file_opens);}
 cases++;
 /* a .txt of exactly UB_ST_SNIFF_BYTES whose only grammar line ends the file is the library's
  * TMPlayer and listed; the same bytes with one more after them are neither (the library's own whole-file verdict) */
 {static char edge[UB_ST_SNIFF_BYTES+2];size_t blank=UB_ST_SNIFF_BYTES-13u;
  memset(edge,'\n',blank);memcpy(edge+blank,"0:00:01:Hello",13);edge[UB_ST_SNIFF_BYTES]=0;
  clear();add_text("/mnt/usb/edge.txt",edge);
  TRY(ub_st_sniff((const uint8_t *)edge,UB_ST_SNIFF_BYTES,1)==UB_ST_FORMAT_TMPLAYER);
  TRY(scan_flat(&list,0)==UB_OK&&list.count==1&&has(&list,"/mnt/usb/edge.txt"));
  edge[UB_ST_SNIFF_BYTES]='x';edge[UB_ST_SNIFF_BYTES+1]=0;
  TRY(ub_st_sniff((const uint8_t *)edge,UB_ST_SNIFF_BYTES+1,1)==UB_ST_FORMAT_NONE);
  TRY(scan_flat(&list,0)==UB_OK&&list.count==0);}
 cases++;
 /* the entry cap is its own reason (4,097 entries, no subfolder: not "Too many
  * folders"); a fallback that is itself partial keeps both reasons */
 clear();for(unsigned i=0;i<UB_FLAT_ENTRIES+1u;i++){snprintf(name,sizeof name,"/mnt/usb/p%04u.jpg",i);add(name);}
 TRY(scan_flat(&list,0)==FLAT_TOO_MANY&&open_dirs==0);
 TRY(request(UB_SUB_Q_LIST_FLAT,"/mnt/usb",22)==UB_OK&&!strcmp(bd.state.dir,"/mnt/usb")&&!strstr(bd.state.message,"folders to search")&&strstr(bd.state.message,"Too many files"));
 clear();for(unsigned i=0;i<UB_MAX_ITEMS+1u;i++){snprintf(name,sizeof name,"/mnt/usb/r%03u.srt",i);add(name);}
 TRY(request(UB_SUB_Q_LIST_FLAT,"/mnt/usb",23)==UB_LIMIT&&bd.state.count==UB_MAX_ITEMS);
 TRY(rendered_kind()==UB_LIST_FALLBACK);   /* C.19: the root's own listing, no folder row in it, is still the fallback */
 TRY(strstr(bd.state.message,"More than 64 subtitle files")&&strstr(bd.state.message,"first 64 entries"));
 cases++;
 /* a listed .txt is the TEXT engine's and passes SELECT's path and listing checks (here no playback
  * runs: NO_ENGINE); one the listing left out is refused as not listed */
 clear();add_text("/mnt/usb/sub.txt","0:00:01:Hello\n");add_text("/mnt/usb/readme.txt","The family's films.\n");
 TRY(request(UB_SUB_Q_LIST,"/mnt/usb",24)==UB_OK&&listed_file("/mnt/usb/sub.txt")&&!listed_file("/mnt/usb/readme.txt"));
 TRY(rendered_kind()==UB_LIST_FOLDER);   /* C.19: a folder's listing */
 TRY(engine_for("/mnt/usb/sub.txt")==&ub_engine_text);
 TRY(select_file("/mnt/usb/sub.txt",25)==UB_NO_ENGINE&&select_file("/mnt/usb/readme.txt",26)==UB_BAD_PATH);
 cases++;
 /* Helper's fonts folder (UB_ST_BUNDLED_FONT_DIR) is never a row of either view and the flat walk never opens it,
  * in any case; every other entry (a folder of the same name elsewhere, one whose name only starts so) is as it was.
  * The ordinary path: the picker opens on sub/, the user switches to All, then opens a subfolder of theirs. */
 stick_with_fonts("sub","helper-fonts");
 ub_test_ctl_lock();bd.hint_start_dir[0]=0;bd.first_pending=0;worker_first_listing();ub_test_ctl_unlock();
 TRY(bd.state.result==UB_OK&&!strcmp(bd.state.dir,"/mnt/usb/sub")&&bd.state.count==4&&!fonts_row());
 TRY(row("..")&&row("Films")&&row("helper-fonts-old")&&row("sub.srt")&&!row("helper-fonts")&&listed_file("/mnt/usb/sub/sub.srt"));
 TRY(request(UB_SUB_Q_LIST_FLAT,"/mnt/usb/sub",30)==UB_OK&&rendered_kind()==UB_LIST_FLAT&&bd.state.count==6&&!fonts_opened&&!file_opens);
 TRY(row("Top.srt")&&row("r.srt")&&row("sub.srt")&&row("Movie.PL.srt")&&row("f.srt")&&row("o.srt")&&!row("stray.srt"));
 TRY(!strcmp(bd.state.message,"All subtitle files on the USB stick"));   /* hiding it is not a partial walk */
 TRY(request(UB_SUB_Q_LIST,"/mnt/usb/sub/Films",31)==UB_OK&&bd.state.count==3&&row("..")&&row("helper-fonts")&&row("Movie.PL.srt"));
 TRY(request(UB_SUB_Q_LIST,"/mnt/usb",32)==UB_OK&&bd.state.count==3&&row("helper-fonts")&&row("sub")&&row("Top.srt"));
 /* FAT matches names without case: the same folder written otherwise is hidden too */
 stick_with_fonts("Sub","HELPER-Fonts");
 TRY(request(UB_SUB_Q_LIST,"/mnt/usb/Sub",33)==UB_OK&&bd.state.count==4&&!fonts_row()&&!row("HELPER-Fonts")&&row("helper-fonts-old"));
 TRY(request(UB_SUB_Q_LIST_FLAT,"/mnt/usb/Sub",34)==UB_OK&&bd.state.count==6&&!fonts_opened&&!row("stray.srt"));
 cases++;
 /* An op the controller does not know is refused (a path's grammar is the wire codec's, subtitle_wire_check). */
 {struct ub_sub_req r;memset(&r,0,sizeof r);r.seq=5;r.op=UB_SUB_SET_ENCODING+1;r.epoch=bd.state.epoch;
  ub_test_ctl_lock();assert(process(&r,0)==UB_BAD_PATH);ub_test_ctl_unlock();}cases++;
 assert(!tries_failed);
 printf("subtitle_flat_catalogue_test passed: %u cases; depth %u, hidden names, sort, 64-file and walk limits, folder fallback\n",cases,UB_FLAT_DEPTH);
 return 0;
}
