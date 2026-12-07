#define _GNU_SOURCE
#include "ub.h"
#include "platform/supervisor/engage_bus.h"
#include "platform/supervisor/ledger.h"
#include "platform/supervisor/system.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* sub/modules.cfg:
 *   [module_id]
 *   enabled=1
 *   key=value      (integer, or a name the option lists)
 * The older sub/disc_style.cfg keys are still read first, so existing sticks
 * keep their settings; modules.cfg wins where both set a value.
 * sub/ub820_menu.cfg (same format) holds what was chosen in Helper's menus and
 * read last, so a menu choice wins over modules.cfg. It is the CONFIG domain of
 * the stick store: read at start through the store, every
 * choice staged per key (one slot per declared option, so a stage never fails),
 * and written by the store's flush: compose() lays this job's frozen choices on
 * the file the flush has just read from the stick; every other key, including
 * keys only the file has, stays exactly as on that stick.
 * The stick is reached only through the player's file layer: the store's tool
 * reads the files; config.c parses the bytes, never a path. */
#define UB_CONFIG_LINES 256
#define UB_CONFIG_FILE_MAX (64u * 1024u)
#define MODULES_STICK UB_UFS_STICK_PREFIX "sub/modules.cfg"
#define DISC_STYLE_STICK UB_UFS_STICK_PREFIX "sub/disc_style.cfg"
#define MENU_STICK UB_UFS_STICK_PREFIX "sub/ub820_menu.cfg"
#define START_RAM_MODULES UB_UFS_RAM_PREFIX "cfg.modules"
#define START_RAM_DISC UB_UFS_RAM_PREFIX "cfg.disc"
#define UNITS_MAX 64u
#ifndef UB_CONFIG_BUDGET_MS
#define UB_CONFIG_BUDGET_MS (UB_STORE_ADMIT_MS + UB_STORE_RUN_MS + 2000u)   /* the start-up read's budget */
#endif

static const struct { const char *key,*module,*option; } legacy[]={
 {"font_percent","external_subtitles","font_percent"},
 {"position","external_subtitles","position"},
 {"bottom_align","external_subtitles","bottom_align"},
 {"native_options","external_subtitles","native_options"},
 {"english_fallback","external_subtitles","english_text"},
 {"usb_log","log","save"},
};

static struct ub_module *find_module(const char *id){
 for(struct ub_module *const *m=ub_modules;*m;m++)if(!strcmp((*m)->id,id))return *m;
 return 0;
}
int ub_module_enabled(const char *id){struct ub_module *m=find_module(id);return m&&m->enabled;}
const struct ub_option *ub_option_find(const char *module,const char *key){
 struct ub_module *m=find_module(module);
 for(const struct ub_option *o=m?m->options:0;o&&o->key;o++)if(!strcmp(o->key,key))return o;
 return 0;
}

static int parse_value(const char *text,const struct ub_option *o,long *out){
 char *end;long v;
 errno=0;v=strtol(text,&end,10);
 if(end!=text&&!errno&&!*end){*out=v;return 0;}
 if(o&&o->names)for(int i=0;o->names[i];i++)if(!strcasecmp(text,o->names[i])){*out=o->min+i;return 0;}
 return -1;
}
/* 0 valid (applied when set), -1 unknown module/key or invalid value. */
static int apply(const char *id,const char *key,const char *text,const char *source,unsigned line,int set){
 struct ub_module *m=find_module(id);long v;
 if(!m){ub_log("config",UB_INFO,"%s:%u: unknown module [%s]",source,line,id);return -1;}
 if(!strcmp(key,"enabled")){
  if(parse_value(text,0,&v)||v<0||v>1){ub_log("config",UB_INFO,"%s:%u: [%s] enabled must be 0 or 1",source,line,id);return -1;}
  if(set)m->enabled=(int)v;
  return 0;
 }
 for(const struct ub_option *o=m->options;o&&o->key;o++){
  if(strcmp(o->key,key))continue;
  if(parse_value(text,o,&v)||v<o->min||v>o->max){ub_log("config",UB_INFO,"%s:%u: [%s] %s=%s out of range %d..%d; default kept",source,line,id,key,text,o->min,o->max);return -1;}
  if(set)*o->value=(int)v;
  return 0;
 }
 ub_log("config",UB_INFO,"%s:%u: [%s] has no option %s",source,line,id,key);return -1;
}
static char *trim(char *s){
 char *e;while(isspace((unsigned char)*s))s++;
 e=s+strlen(s);while(e>s&&isspace((unsigned char)e[-1]))*--e=0;
 return s;
}
/* One line of text[0..n) at *at into buf (fgets's rules: at most sizeof buf-1 bytes, the newline
 * kept). 0 at the end. */
static int next_line(const char *text,size_t n,size_t *at,char *buf,size_t cap,int *cut){
 size_t k=0;
 *cut=0;
 if(*at>=n)return 0;
 while(*at<n&&k<cap-1){char c=text[(*at)++];buf[k++]=c;if(c=='\n')break;}
 buf[k]=0;
 if(k&&buf[k-1]!='\n'&&*at<n){*cut=1;while(*at<n&&text[(*at)++]!='\n'){}}   /* the rest of a long line goes with it */
 return 1;
}
/* The one grammar of these files: the start-up reader, compose's
 * rewrite and compose's check of its own output all classify a line here. line is one line as
 * next_line returned it (not cut); section follows the reader's rule: a valid header starts a
 * section, a malformed one ends the current section. For CL_ASSIGN *key and *value point into work,
 * trimmed, the comment removed. */
#define CFG_LINE_BYTES 256
#define CFG_SECTION_BYTES 64
enum { CL_BLANK, CL_SECTION, CL_BAD_SECTION, CL_ASSIGN, CL_NO_EQ };
static int cfg_line(const char *line,char work[CFG_LINE_BYTES],char section[CFG_SECTION_BYTES],char **key,char **value){
 char *p,*eq,*hash;
 snprintf(work,CFG_LINE_BYTES,"%s",line);
 if((hash=strchr(work,'#')))*hash=0;
 p=trim(work);if(!*p)return CL_BLANK;
 if(*p=='['){
  char *close=strchr(p,']');
  if(!close||close[1]||close-p-1<=0||(size_t)(close-p-1)>=CFG_SECTION_BYTES){section[0]=0;return CL_BAD_SECTION;}
  memcpy(section,p+1,(size_t)(close-p-1));section[close-p-1]=0;return CL_SECTION;
 }
 if(!(eq=strchr(p,'=')))return CL_NO_EQ;
 *eq=0;*key=trim(p);*value=trim(eq+1);
 return CL_ASSIGN;
}
/* Parses text[0..n) (a file's bytes). legacy_keys: disc_style.cfg's keys; menu: the menu file,
 * applied only when it is read whole (else -2, nothing applied). 0 read. */
static int parse_text(const char *name,const char *text,size_t n,int legacy_keys,int menu){
 char buf[CFG_LINE_BYTES],work[CFG_LINE_BYTES],section[CFG_SECTION_BYTES]="";unsigned line=0;size_t at=0;int whole=1,cut;
 for(int pass=menu?0:1;pass<2;pass++){
  at=0;line=0;section[0]=0;
  while(line<UB_CONFIG_LINES&&next_line(text,n,&at,buf,sizeof buf,&cut)){
   char *key=0,*value=0;int kind;
   line++;
   if(cut){if(pass)ub_log("config",UB_ALWAYS,"%s:%u: line longer than %u characters ignored",name,line,(unsigned)sizeof buf-2);if(menu)whole=0;continue;}
   kind=cfg_line(buf,work,section,&key,&value);
   if(kind==CL_BLANK||kind==CL_SECTION)continue;
   if(kind==CL_BAD_SECTION){if(pass)ub_log("config",UB_INFO,"%s:%u: bad section",name,line);continue;}
   if(kind==CL_NO_EQ){if(pass)ub_log("config",UB_INFO,"%s:%u: expected key=value",name,line);continue;}
   if(legacy_keys){
    unsigned i;for(i=0;i<sizeof legacy/sizeof *legacy;i++)if(!strcmp(key,legacy[i].key))break;
    if(pass&&i<sizeof legacy/sizeof *legacy)apply(legacy[i].module,legacy[i].option,value,name,line,1);
    continue;
   }
   if(!section[0]){if(pass)ub_log("config",UB_INFO,"%s:%u: %s outside a [module] section",name,line,key);continue;}
   if(pass)apply(section,key,value,name,line,1);
  }
  if(line==UB_CONFIG_LINES&&at<n)whole=0;
  if(!pass&&!whole){ub_log("config",UB_ALWAYS,"%s: saved choices exceed parser limits; entire file ignored and not rewritten",name);return -2;}
  if(pass&&!whole&&!menu)ub_log("config",UB_ALWAYS,"%s: only the first %u lines are read",name,line);
 }
 ub_log("config",UB_ALWAYS,"read %s (%u lines)",name,line);
 return 0;
}

/* ---- the CONFIG domain ------------------------------------------------------------------------------ */
static const struct ub_option *unit_opt[UNITS_MAX];
static struct ub_module *unit_mod[UNITS_MAX];
static int frozen_value[UNITS_MAX];
static struct ub_ledger_unit units[UNITS_MAX];
static struct ub_ledger ledger;
static unsigned unit_count;
static int menu_known_at_start;
int ub_menu_known_at_start(void){return menu_known_at_start;}
static void units_init(void){
 unit_count=0;
 for(struct ub_module *const *mm=ub_modules;*mm;mm++)
  for(const struct ub_option *o=(*mm)->options;o&&o->key;o++){
   if(unit_count==UNITS_MAX){ub_log("config",UB_ALWAYS,"more than %u options: [%s] %s is not saved",UNITS_MAX,(*mm)->id,o->key);continue;}
   unit_opt[unit_count]=o;unit_mod[unit_count]=*mm;unit_count++;
  }
 ub_ledger_init(&ledger,units,unit_count);
}
static int unit_of(const struct ub_option *o){
 for(unsigned i=0;i<unit_count;i++)if(unit_opt[i]==o)return (int)i;
 return -1;
}
/* The value as the file spells it: the option's name for it, else the number. */
static int value_text(const struct ub_option *o,int v,char *out,size_t cap){
 if(o->names&&v>=o->min){int k=v-o->min,i;for(i=0;i<k&&o->names[i];i++){}if(i==k&&o->names[k])return snprintf(out,cap,"%s",o->names[k]);}
 return snprintf(out,cap,"%d",v);
}
static int cas_on[UNITS_MAX],cas_expect[UNITS_MAX],frozen_cas[UNITS_MAX],frozen_expect[UNITS_MAX];
static uint32_t stage(const struct ub_option *o,int value,unsigned urgency,uint32_t chg,int cas,int expect);
uint32_t ub_config_stage(const struct ub_option *o,int value,unsigned urgency,uint32_t chg){return stage(o,value,urgency,chg,0,0);}
uint32_t ub_config_stage_cas(const struct ub_option *o,int value,int expect,unsigned urgency,uint32_t chg){return stage(o,value,urgency,chg,1,expect);}
static uint32_t stage(const struct ub_option *o,int value,unsigned urgency,uint32_t chg,int cas,int expect){
 int i=unit_of(o);uint32_t stamp;
 if(ub_engage_in_store_event())ub_log("config",UB_ALWAYS,"defect: a choice staged inside a store event (the change still holds)");
#ifdef UB_CONFIG_STAGE_GUARD
 if(ub_engage_in_store_event())abort();
#endif
 if(value<o->min)value=o->min;
 if(value>o->max)value=o->max;
 *o->value=value;
 if(i<0)return 0;
 cas_on[i]=cas;cas_expect[i]=expect;   /* the newest stage's condition (it replaces an older pending one) */
 stamp=ub_ledger_stage(&ledger,(unsigned)i,chg);
 ub_engage_changed(UB_STORE_D_CONFIG,urgency);
 ub_sys_changed();
 return stamp;
}
void ub_config_unstage(const struct ub_option *o){
 int i=unit_of(o);
 if(ub_engage_in_store_event())ub_log("config",UB_ALWAYS,"defect: a change withdrawn inside a store event (the drop still happens)");
 if(i>=0)ub_ledger_drop(&ledger,(unsigned)i);   /* the ledger's drop: nothing of it is written later */
}
void ub_config_settled(const struct ub_option *o,struct ub_config_settled *out){
 int i=unit_of(o);
 memset(out,0,sizeof *out);out->saved=0xffu;
 if(i<0)return;
 out->chg=units[i].last_chg;out->saved=units[i].last_saved;out->reason=units[i].last_reason;out->media_gen=units[i].last_gen;
 out->current=out->saved==UB_STORE_SAVED&&ub_engage_gen_current(out->media_gen);   /* saved on the stick in now */
}
void ub_config_first_settled(const struct ub_option *o,struct ub_config_settled *out){
 int i=unit_of(o);
 memset(out,0,sizeof *out);out->saved=0xffu;
 if(i<0)return;
 out->chg=units[i].first_chg;out->saved=units[i].first_saved;out->reason=units[i].first_reason;out->media_gen=units[i].first_gen;
 out->current=out->saved==UB_STORE_SAVED&&ub_engage_gen_current(out->media_gen);
}
static void freeze_one(void *user,unsigned i){(void)user;frozen_value[i]=*unit_opt[i]->value;frozen_cas[i]=cas_on[i];frozen_expect[i]=cas_expect[i];}
static uint32_t dom_freeze(void *user){(void)user;return ub_ledger_freeze(&ledger,freeze_one,0);}
/* The batch's unit for [section] key, or -1. */
static int batch_unit(const char *section,const char *key){
 for(unsigned i=0;i<unit_count;i++)
  if(ub_ledger_in_batch(&ledger,i)&&!strcmp(unit_mod[i]->id,section)&&!strcmp(unit_opt[i]->key,key))return (int)i;
 return -1;
}
struct out_buf { uint8_t *p; uint32_t cap,used; int over; };
static void put(struct out_buf *b,const char *s,size_t n){if(b->used+n>b->cap){b->over=1;return;}memcpy(b->p+b->used,s,n);b->used+=(uint32_t)n;}
static void put_s(struct out_buf *b,const char *s){put(b,s,strlen(s));}
static void put_unit(struct out_buf *b,unsigned i){
 char v[48];
 put_s(b,unit_opt[i]->key);put_s(b,"=");value_text(unit_opt[i],frozen_value[i],v,sizeof v);put_s(b,v);put_s(b,"\n");
}
/* An edited line keeps its inline comment (a hand-edited note survives the save): every byte from
 * the '#' up to the line's LF, a CR included (the reader cuts lines only at LF). */
static void put_unit_noted(struct out_buf *b,unsigned i,const char *line){
 const char *h=strchr(line,'#');char v[48];
 if(!h){put_unit(b,i);return;}
 put_s(b,unit_opt[i]->key);put_s(b,"=");value_text(unit_opt[i],frozen_value[i],v,sizeof v);put_s(b,v);put_s(b," ");
 put(b,h,strcspn(h,"\n"));put_s(b,"\n");
}
/* The batch's units as base holds them (the reader's rule): line[k] an assignment of k in a valid
 * section of its module (compose replaces every such line in place); have[k] and value[k] the last
 * one that the reader would apply. */
static void base_units(const uint8_t *base,uint32_t n,unsigned char *line,unsigned char *have,int *value){
 char buf[CFG_LINE_BYTES],work[CFG_LINE_BYTES],section[CFG_SECTION_BYTES]="";size_t at=0;int cut;
 memset(line,0,UNITS_MAX);memset(have,0,UNITS_MAX);
 while(next_line((const char *)base,n,&at,buf,sizeof buf,&cut)){
  char *key=0,*val=0;int k;long v;
  if(cut||cfg_line(buf,work,section,&key,&val)!=CL_ASSIGN||!section[0]||(k=batch_unit(section,key))<0)continue;
  line[k]=1;
  if(!parse_value(val,unit_opt[k],&v)&&v>=unit_opt[k]->min&&v<=unit_opt[k]->max){have[k]=1;value[k]=(int)v;}
 }
}
/* A batch unit compose writes: not one whose compare-and-set expectation the stick's own value
 * (absent: 0) does not meet (ub_config_stage_cas: never a value onto another stick's). */
static unsigned char cas_missed[UNITS_MAX];
static uint32_t cas_mark;
static int unit_writes(unsigned i){return ub_ledger_in_batch(&ledger,i)&&!cas_missed[i];}
/* compose's own output as the next start reads it (the reader's grammar and limits, menu rule: read
 * whole or not at all): 0 when it is read whole and every unit it writes reads back as its frozen
 * value (the last valid assignment in a valid section wins, as when it is applied). */
static int compose_reads_back(const uint8_t *text,uint32_t n){
 static unsigned char line[UNITS_MAX],have[UNITS_MAX];static int value[UNITS_MAX];
 char buf[CFG_LINE_BYTES];size_t at=0;unsigned count=0;int cut;
 while(next_line((const char *)text,n,&at,buf,sizeof buf,&cut))if(++count>UB_CONFIG_LINES||cut)return -1;
 base_units(text,n,line,have,value);
 for(unsigned i=0;i<unit_count;i++)if(unit_writes(i)&&(!have[i]||value[i]!=frozen_value[i]))return -1;
 return 0;
}
/* The batch's keys of section that the stick has no line for (put at the end of that section). */
static void put_missing(struct out_buf *b,const char *section,unsigned char *written,const unsigned char *line){
 for(unsigned i=0;i<unit_count;i++)
  if(unit_writes(i)&&!written[i]&&!line[i]&&!strcmp(unit_mod[i]->id,section)){put_unit(b,i);written[i]=1;}
}
/* The file to write is base with only this batch's frozen keys replaced in place (every line of
 * the key in a valid section of its module, repeated sections included) or, missing, added at the end
 * of their section or in a new one; laid out by the reader's own grammar (cfg_line) and reported
 * written only if the reader reads it back. An unterminated last line stays as it was: it is
 * followed only by what has to be added, and one the reader takes whole only without its newline
 * (CFG_LINE_BYTES-1 bytes) stays last when it is a comment or a blank line (a hand-edited file
 * is never refused for its last line). A base over the parser's limits is never rewritten (-1).
 * 1: the stick already holds exactly this. */
static int dom_compose(void *user,uint32_t mark,const uint8_t *base,uint32_t n,int source,uint8_t *out,uint32_t cap,uint32_t *used){
 static const char head[]="# Written by the UB820 Helper menu and read after modules.cfg, so these win.\n"
                          "# Delete this file to use modules.cfg alone.\n";
 static unsigned char line_of[UNITS_MAX],have[UNITS_MAX];static int value[UNITS_MAX];
 struct out_buf b={out,cap,0,0};unsigned char written[UNITS_MAX];
 char line[CFG_LINE_BYTES],work[CFG_LINE_BYTES],section[CFG_SECTION_BYTES]="",ending[CFG_SECTION_BYTES],held[CFG_LINE_BYTES]="";
 size_t at=0;unsigned count=0;int cut,held_kind=CL_BLANK,pending=0;
 (void)user;
 memset(written,0,sizeof written);
 if(n&&memchr(base,0,n))return -1;   /* not text the writer can keep whole (a NUL hides the rest of its line): never rewritten */
 base_units(base,n,line_of,have,value);
 cas_mark=mark;
 for(unsigned i=0;i<unit_count;i++)
  cas_missed[i]=(unsigned char)(ub_ledger_in_batch(&ledger,i)&&frozen_cas[i]&&(have[i]?value[i]:0)!=frozen_expect[i]);
 for(unsigned i=0;i<unit_count;i++)if(unit_writes(i))pending=1;
 if(!pending){
  /* nothing of this batch to write (a withdrawn change, or every compare-and-set missed): the base
   * byte for byte: an existing target is never replaced, so its .old is kept (an empty target gets no
   * header); a base read from .old or the legacy file is put back as it is, an absent one stays empty */
  if(n>cap)return -1;
  if(n)memcpy(out,base,n);
  *used=n;
  return source==UB_STORE_SRC_TARGET?1:0;
 }
 pending=0;
 if(!n)put_s(&b,head);
 while(next_line((const char *)base,n,&at,line,sizeof line,&cut)){
  char *key=0,*val=0;int kind,k;
  if(++count>UB_CONFIG_LINES||cut)return -1;   /* not read whole: not rewritten */
  memcpy(ending,section,sizeof ending);
  kind=cfg_line(line,work,section,&key,&val);
  if((kind==CL_SECTION||kind==CL_BAD_SECTION)&&ending[0])put_missing(&b,ending,written,line_of);   /* the batch's new keys at the end of their section */
  if(kind==CL_ASSIGN&&section[0]&&(k=batch_unit(section,key))>=0&&unit_writes((unsigned)k)){put_unit_noted(&b,(unsigned)k,line);written[k]=1;continue;}
  if(!strchr(line,'\n')){snprintf(held,sizeof held,"%s",line);held_kind=kind;break;}   /* the last line, unterminated */
  put_s(&b,line);
 }
 for(unsigned i=0;i<unit_count;i++)if(unit_writes(i)&&!written[i])pending=1;
 if(held[0]){
  if(!pending)put_s(&b,held);                                            /* exactly as it was */
  else if(strlen(held)<CFG_LINE_BYTES-1){put_s(&b,held);put_s(&b,"\n");held[0]=0;}
  else if(held_kind!=CL_BLANK&&held_kind!=CL_NO_EQ)return -1;           /* an assignment or a header of 255 bytes with no newline, and something to follow it */
 }
 if(pending){
  if(section[0])put_missing(&b,section,written,line_of);
  for(unsigned i=0;i<unit_count;i++){
   if(!unit_writes(i)||written[i])continue;
   put_s(&b,"\n[");put_s(&b,unit_mod[i]->id);put_s(&b,"]\n");
   put_missing(&b,unit_mod[i]->id,written,line_of);
  }
  if(held[0])put_s(&b,held);                                             /* a comment that must stay last */
 }
 if(b.over||compose_reads_back(out,b.used))return -1;
 *used=b.used;
 return source==UB_STORE_SRC_TARGET&&b.used==n&&!memcmp(out,base,n)?1:0;
}
/* STORE_GET(CONFIG, "section.key"): the value in effect. */
static int dom_lookup(void *user,const uint8_t *key,uint16_t len,int current,uint8_t *out,uint16_t cap){
 char k[96];const char *dot;int n;(void)user;(void)current;
 if(!len||len>=sizeof k)return -1;
 memcpy(k,key,len);k[len]=0;
 if(!(dot=strchr(k,'.')))return -1;
 for(unsigned i=0;i<unit_count;i++){
  char v[48];
  if(strncmp(unit_mod[i]->id,k,(size_t)(dot-k))||unit_mod[i]->id[dot-k]||strcmp(unit_opt[i]->key,dot+1))continue;
  n=value_text(unit_opt[i],*unit_opt[i]->value,v,sizeof v);
  if(n<0||n>cap)return -1;
  memcpy(out,v,(size_t)n);return n;
 }
 return -1;
}
static const struct ub_store_domain config_domain={UB_STORE_D_CONFIG,UB_STORE_K_OVERLAY,0,MENU_STICK,0,0,UB_CONFIG_FILE_MAX,0,0,
                                                   dom_freeze,dom_compose,dom_lookup,0,0,0};

/* ---- start-up: modules.cfg, disc_style.cfg (one read job) and the CONFIG view ---------------------- */
static char modules_text[UB_CONFIG_FILE_MAX+1],disc_text[UB_CONFIG_FILE_MAX+1],menu_text[UB_CONFIG_FILE_MAX+1];
static size_t modules_n,disc_n,menu_n;
static int modules_rc=-1,disc_rc=-1,menu_rc=-1;   /* 0 read, 1 absent, -1 not read */
static int start_done,viewed,started;
/* The generations the start-up read and the menu view were handed over on. What they gave
 * applies only while that generation is still the current one when the modules start: a stale view
 * makes the menu unknown again, and a read of another attachment is unknown, never absent. */
static uint32_t start_gen,menu_gen;
static int load_ram(const char *path,char *out,size_t *n){
 int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);ssize_t r;*n=0;
 if(fd<0)return -1;
 while(*n<UB_CONFIG_FILE_MAX&&(r=read(fd,out+*n,UB_CONFIG_FILE_MAX-*n))>0)*n+=(size_t)r;
 close(fd);out[*n]=0;return 0;
}
static int op_rc(const struct ub_store_result *r,unsigned k){
 uint8_t c=r->op_class[0][k];
 return c==UB_UFS_DONE?0:c==UB_UFS_ABSENT?1:-1;
}
static void start_event(struct ub_engage_job *job,const struct ub_store_event *ev){
 (void)job;
 if(ev->kind!=UB_STORE_EV_JOB_DONE)return;
 modules_rc=op_rc(&ev->u.job.res,0);disc_rc=op_rc(&ev->u.job.res,1);start_gen=ev->u.job.res.media_gen;
 /* the outputs are valid only inside this handler */
 if(!modules_rc&&load_ram(START_RAM_MODULES,modules_text,&modules_n))modules_rc=-1;
 if(!disc_rc&&load_ram(START_RAM_DISC,disc_text,&disc_n))disc_rc=-1;
 start_done=1;
}
static struct ub_engage_job start_job={start_event};
#ifdef UB_HOST_TEST
void ub_config_test_start_event(const struct ub_store_event *ev);
void ub_config_test_start_event(const struct ub_store_event *ev){start_event(0,ev);}
#endif
static void config_event(void *user,const struct ub_store_event *ev){
 (void)user;
 if(ev->kind==UB_STORE_EV_DOMAIN_SETTLED){
  {static unsigned char missed[UNITS_MAX];
   for(unsigned i=0;i<unit_count;i++)missed[i]=(unsigned char)(ev->u.settled.mark&&ev->u.settled.mark==cas_mark&&units[i].fly&&cas_missed[i]);
   ub_ledger_settled(&ledger,ev->u.settled.mark,ev->u.settled.saved,ev->u.settled.reason,ev->u.settled.media_gen);
   /* not written because the stick holds another value than the stage expected: settled, never SAVED */
   for(unsigned i=0;i<unit_count;i++)if(missed[i]&&units[i].last_saved==UB_STORE_SAVED){units[i].last_saved=UB_STORE_NOT_SAVED;units[i].last_reason=UB_STORE_W_COMPOSE;units[i].last_gen=0;}}
  ub_sys_changed();
  /* the owners of the keys hear it in their pass (a kick only records; the pass runs after the
   * handler): e.g. the subtitle look publishes Classic's settlement on its STYLE topic */
  for(unsigned i=0;i<unit_count;i++)ub_engage_kick(unit_mod[i]);
  if(ev->u.settled.mark||ev->u.settled.saved!=UB_STORE_APPLIED_ONLY){
   char o[96];
   ub_log("config",UB_INFO,"menu choices %s",ub_ledger_outcome(ev->u.settled.saved,ev->u.settled.reason,o,sizeof o));
  }
  return;
 }
 if(ev->kind!=UB_STORE_EV_DOMAIN_VIEWED)return;
 if(started){ub_log("config",UB_INFO,"%s read again: the next save composes from it",MENU_STICK);return;}   /* a merge base only */
 if(!ev->u.view.media_gen||(!ev->u.view.bytes&&ev->u.view.n)){   /* not current any more: unknown again */
  viewed=0;menu_rc=-1;menu_n=0;menu_gen=0;
  return;
 }
 menu_rc=-1;
 if(ev->source==UB_STORE_SRC_ABSENT){menu_rc=1;menu_n=0;}
 else if(ev->u.view.n<=UB_CONFIG_FILE_MAX){memcpy(menu_text,ev->u.view.bytes,ev->u.view.n);menu_n=ev->u.view.n;menu_text[menu_n]=0;menu_rc=0;}
 menu_gen=ev->u.view.media_gen;viewed=1;
}
/* With a store: only what was read on the generation current now applies (the attachment may have
 * changed after a handover; the two reads may even come from two attachments). */
static void startup_current(void){
 if(!ub_engage_store())return;
 if((modules_rc>=0||disc_rc>=0)&&!ub_engage_gen_current(start_gen)){
  ub_log("config",UB_ALWAYS,"modules.cfg and disc_style.cfg were read from another USB attachment than the current one; not used (unknown)");
  modules_rc=disc_rc=-1;
 }
 if(menu_rc>=0&&!ub_engage_gen_current(menu_gen)){
  ub_log("config",UB_ALWAYS,"%s was read from another USB attachment than the current one; not used (unknown)",MENU_STICK);
  menu_rc=-1;
 }
}
static void apply_files(void){
 int legacy=-1,menu=-1;
 if(!disc_rc)legacy=parse_text(DISC_STYLE_STICK,disc_text,disc_n,1,0);
 if(modules_rc||parse_text(MODULES_STICK,modules_text,modules_n,0,0)){
  if(legacy)ub_log("config",UB_ALWAYS,"no modules.cfg (%s)%s; defaults used",modules_rc>0?"absent":"not read",disc_rc>0?"":", nor disc_style.cfg");
 }
 if(!menu_rc)menu=parse_text(MENU_STICK,menu_text,menu_n,0,1);
 menu_known_at_start=menu_rc==1||!menu;
 if(!menu_known_at_start)ub_log("config",UB_ALWAYS,"%s could not be read; menu choices are kept in RAM, and saved together with the file's own once it reads",MENU_STICK);
 ub_sys_flag(UB_SYS_F_MENU_KNOWN,menu_known_at_start);
}
#ifdef UB_HOST_TEST
#ifndef UB_CONFIG_DIR
#define UB_CONFIG_DIR "."
#endif
/* Tests without a store: the three files from UB_CONFIG_DIR (the store's start-up read stands for
 * this; with a store, engage_loop_test.c, the production path below runs). */
static void test_file(const char *name,char *out,size_t *n,int *rc){
 char path[512];const char *dir=getenv("UB_TEST_CONFIG_DIR");
 snprintf(path,sizeof path,"%s/%s",dir?dir:UB_CONFIG_DIR,name);
 *rc=load_ram(path,out,n)?(errno==ENOENT?1:-1):0;
}
#endif
/* Without a readable modules.cfg every module runs with its defaults; the log says so. */
void ub_config_load(void){
 units_init();
 start_done=viewed=started=0;modules_rc=disc_rc=menu_rc=-1;start_gen=menu_gen=0;
 {
  struct ub_store_job_spec sp;uint64_t end=ub_now_ms()+UB_CONFIG_BUDGET_MS;uint32_t id;
  if(ub_engage_domain(&config_domain,config_event)&&ub_engage_store())ub_log("config",UB_ALWAYS,"the menu choices' store domain is not available: choices apply until power off");
  memset(&sp,0,sizeof sp);
  sp.kind=UB_STORE_J_READ;sp.startup=1;sp.run_count=1;sp.op_count=2;
  sp.ops[0].op=UB_UFS_OP_READ;sp.ops[0].stick=MODULES_STICK;sp.ops[0].ram=START_RAM_MODULES;
  sp.ops[1].op=UB_UFS_OP_READ;sp.ops[1].stick=DISC_STYLE_STICK;sp.ops[1].ram=START_RAM_DISC;
  if(ub_engage_submit(&sp,&start_job,&id))start_done=1;   /* no store: nothing is read */
  while(ub_now_ms()<end){
   struct ub_store_state_hdr st;
   ub_engage_status(&st);
   if(start_done&&(viewed||!ub_engage_store()||(st.media_state!=UB_STORE_M_READABLE&&st.media_state!=UB_STORE_M_VERIFIED)))break;
   ub_engage_idle(100);
  }
  if(ub_engage_store()&&(!start_done||!viewed))ub_log("config",UB_ALWAYS,"start-up read %s; what was not read is unknown",start_done?"done without the menu choices' file":"not finished in its budget");
 }
#ifdef UB_HOST_TEST
 if(!ub_engage_store()){
  test_file("disc_style.cfg",disc_text,&disc_n,&disc_rc);
  test_file("modules.cfg",modules_text,&modules_n,&modules_rc);
  test_file("ub820_menu.cfg",menu_text,&menu_n,&menu_rc);
 }
#endif
 startup_current();
 apply_files();
 started=1;
}
#ifdef UB_HOST_TEST
/* Tests: the CONFIG domain itself and its event handler. */
const struct ub_store_domain *ub_config_test_domain(void);
const struct ub_store_domain *ub_config_test_domain(void){return &config_domain;}
void ub_config_test_event(const struct ub_store_event *ev);
void ub_config_test_event(const struct ub_store_event *ev){config_event(0,ev);}
#endif
