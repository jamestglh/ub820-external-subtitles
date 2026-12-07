/* The io thread of apl_meda_bdplay with Helper: the stick's listings and the
 * engines' file probes, off the controller's thread, and the path rules both share. Stateless.
 *
 * The controller posts jobs and takes their results; the io thread runs them. A job carries a ticket the
 * controller chose and the result echoes it: the meaning (which candidate, which request, which playback)
 * stays with the controller, which drops a result whose ticket is no longer current. Two latest-value slots:
 * a probe (taken first) and a listing; two result cells: the probe's {ticket, rc} and the one catalogue cell
 * (FREE, WORKING: the io thread writes the list in place, READY: the controller reads it in place, then frees
 * it). A listing runs in one-directory slices, each under its own LOCK_SH of the store's lock and its own
 * attachment bracket (K0 before, K1 after, both against the identity of the request's first slice); probes
 * run between slices, with no hold.
 * Lock waits never sleep in a job: a busy attempt is retried 10 ms later, probes served meanwhile;
 * LIST and LIST_FLAT give up after UB_PICK_BUDGET_MS of busy attempts (probe time never counted), START 10 s
 * after its first attempt. */
#ifndef UB_BDPLAY_IO_H
#define UB_BDPLAY_IO_H
#include <stdint.h>
#include "features/subtitles/model/subtitle_ops.h"   /* struct ub_item, UB_PATH_BYTES, UB_MAX_ITEMS, the results */
#include "hosts/bdplay/bdplay.h"

struct ub_catalogue {
 uint32_t count,kind;   /* kind: ub_sub_list_kind, written by the io thread with the list (the CATALOGUE's kind) */
 char dir[UB_PATH_BYTES],message[128];
 struct ub_item items[UB_MAX_ITEMS];
};
enum { PICK_LIST=1, PICK_FLAT, PICK_START };
#define PICK_BUSY (-2)
#define PICK_CHANGED (-3)
#define PICK_NO_LOCK (-4)
#define PICK_NO_STICK (-5)
#ifndef UB_PICK_BUDGET_MS
#define UB_PICK_BUDGET_MS 200u             /* LIST, LIST_FLAT: busy lock attempts, 10 ms each, before "busy" */
#endif
#ifndef UB_FIRST_PENDING_MS
#define UB_FIRST_PENDING_MS 10000u         /* START: its lock attempts end this long after the first */
#endif
#define UB_IO_ATTEMPT_MS 10u               /* between two lock attempts */

/* ---- the controller's thread ---- */
/* the engine's probe of path (valid_path) as job ticket (never 0); replaces a probe not yet taken */
void ub_io_probe(uint32_t ticket, const struct sub_engine *e, const char *path) UB_BD_LOCAL;
void ub_io_probe_clear(uint32_t ticket) UB_BD_LOCAL;      /* the probe not taken yet, if it is still ticket's */
/* 1: a probe's result (taken); *keyed 1 when the engine's file_key gave the file's key (a passed probe only) */
int ub_io_take_probe(uint32_t *ticket, int *rc, unsigned char key[32], int *keyed) UB_BD_LOCAL;
/* one listing request (PICK_*; arg: the folder, the fallback folder, the start folder); replaces a queued one,
 * cancels a running one, frees a READY cell nobody took */
void ub_io_list(uint32_t ticket, int kind, const char *arg) UB_BD_LOCAL;
void ub_io_list_cancel(uint32_t ticket) UB_BD_LOCAL;
/* 1: a READY catalogue cell: its ticket, result (UB_OK, UB_LIMIT, UB_*, PICK_*), message that replaces the
 * list's own (or 0) and the list, read in place until ub_io_list_done */
int ub_io_take_list(uint32_t *ticket, int *rc, const char **msg, const struct ub_catalogue **list) UB_BD_LOCAL;
void ub_io_list_done(void) UB_BD_LOCAL;
/* ---- the io thread (ub_io_main, bdplay.h; bootstrap starts it before the controller) ---- */
/* one unit of the io thread's work (a probe, a lock attempt with its directory, a retired listing): 1 done,
 * 0 nothing runnable (*wait_ms: until a listing's next lock attempt, -1 none) */
int ub_io_step(int *wait_ms) UB_BD_LOCAL;

/* ---- names and paths on the stick (the controller's checks and the listings' rows) ---- */
__attribute__((unused)) static void zero(void *v, unsigned long n) {
 unsigned char *p=(unsigned char *)v; while(n--) *p++=0;
}
__attribute__((unused)) static unsigned long length(const char *p, unsigned long cap) {
 unsigned long n=0; while(n<cap && p[n]) n++; return n;
}
__attribute__((unused)) static void copy(char *d, const char *s, unsigned long cap) {
 unsigned long i=0; if(!cap)return;
 while(i+1<cap && s[i]) {d[i]=s[i];i++;} d[i]=0;
}
/* A cut label must not end inside a UTF-8 character: the native CTK drops
 * such a label. Bytes that are not UTF-8 are copied as they are. */
__attribute__((unused)) static void copy_label(char *d, const char *s, unsigned long cap) {
 unsigned long n,i;unsigned char lead;
 copy(d,s,cap);n=length(d,cap);if(!s[n])return;
 for(i=n;i && n-i<3 && ((unsigned char)d[i-1]&0xc0)==0x80;i--);
 if(!i)return;
 lead=(unsigned char)d[i-1];
 if(lead>=0xc0 && n-(i-1)<(unsigned long)(lead>=0xf0?4:lead>=0xe0?3:2))d[i-1]=0;
}
__attribute__((unused)) static int equal(const char *a,const char *b) {
 while(*a && *a==*b) {a++;b++;} return *a==*b;
}
__attribute__((unused)) static unsigned char lower(unsigned char c) {
 return c>='A'&&c<='Z' ? (unsigned char)(c+32):c;
}
__attribute__((unused)) static int name_compare(const char *a,const char *b) {
 while(*a && lower((unsigned char)*a)==lower((unsigned char)*b)){a++;b++;}
 return (int)lower((unsigned char)*a)-(int)lower((unsigned char)*b);
}
/* a name ending in ".<a><b><c>", any case */
__attribute__((unused)) static int ext_name(const char *s,char a,char b,char c) {
 unsigned long n=length(s,UB_PATH_BYTES);
 return n>4 && n<UB_PATH_BYTES && s[n-4]=='.' && lower(s[n-3])==a && lower(s[n-2])==b && lower(s[n-1])==c;
}
/* a .txt: TEXT reads it as its content says (SRT or TMPlayer); the listing offers one only when ub_st_sniff
 * recognises its first 4 KiB (io.c txt_recognised) */
__attribute__((unused)) static int txt_name(const char *s) {return ext_name(s,'t','x','t');}
/* a name TEXT reads: .srt, or a .txt. A SELECT from the menu names a listed file (listed_file), so a .txt chosen
 * there was recognised; a remembered file, a RELOAD and the player's own Open name theirs without a listing, and
 * TEXT reads such a .txt by its content (ub_st_sniff, else SRT). */
__attribute__((unused)) static int text_name(const char *s) {return ext_name(s,'s','r','t')||txt_name(s);}
__attribute__((unused)) static int valid_name(const char *s, unsigned long cap) {
 unsigned long i,n=length(s,cap);
 if(!n || n==cap || equal(s,".") || equal(s,".."))return 0;
 for(i=0;i<n;i++)if((unsigned char)s[i]<32 || (unsigned char)s[i]==127 || s[i]=='/' || s[i]=='\\')return 0;
 return 1;
}
__attribute__((unused)) static int valid_path(const char *s) {
 static const char root[]="/mnt/usb";
 unsigned long i,n=length(s,UB_PATH_BYTES),begin=1;
 if(n<8 || n>UB_PATH_LIMIT)return 0;
 for(i=0;i<8;i++)if(s[i]!=root[i])return 0;
 if(n>8 && s[8]!='/')return 0;
 if(n>8 && s[n-1]=='/')return 0;
 for(i=0;i<=n;i++) {
  unsigned char c=(unsigned char)s[i];
  if(i<n && (c<32 || c==127 || c=='\\'))return 0;
  if(i>0 && (c=='/' || c==0)) {
   unsigned long size=i-begin;
   if(!size || (size==1 && s[begin]=='.') || (size==2 && s[begin]=='.' && s[begin+1]=='.'))return 0;
   begin=i+1;
  }
 }
 return 1;
}
/* a hidden file (its name starts with a dot): never a subtitle source (an
 * older Helper's /mnt/usb/sub/.ub820_fallback*.srt stays ignored) */
__attribute__((unused)) static int hidden_file(const char *path){
 const char *b=path,*p;
 for(p=path;*p;p++)if(*p=='/')b=p+1;
 return *b=='.';
}
__attribute__((unused)) static int join(char *out,const char *dir,const char *name) {
 unsigned long a=length(dir,UB_PATH_BYTES),b=length(name,UB_PATH_BYTES),i;
 if(a+b+1>UB_PATH_LIMIT)return 0;
 copy(out,dir,UB_PATH_BYTES);out[a++]='/';
 for(i=0;i<=b;i++)out[a+i]=name[i];
 return valid_path(out);
}
#endif
