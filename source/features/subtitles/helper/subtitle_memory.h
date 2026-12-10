/* Helper side of the subtitle memory. Included by module.c after engage_core.h and style.h.
 *
 * - The player's own subtitle settings live in play_dat (8 bytes, RAM):
 *   0 position, 1 luminance, 2 size, 3 sync, 4 character code, 5 on.
 *   Position and size chosen in the player's menus are saved globally to
 *   sub/ub820_menu.cfg. The sync offset is per film, in ms, and only from a
 *   commit of bdplay's controller (a STORE_COMMIT_SUBMEM, or a row edit's
 *   STORE_STAGE_SUBMEM), never from play_dat; the character code is no longer kept.
 * - The last folder where a file was chosen is kept in
 *   sub/ub820_subtitles.cfg and handed to the next playback's browser.
 * Nothing here waits on the player: play_dat is read without its lock, and
 * the file is the store's SUBMEM domain (module.c). */
#ifndef UB_SUBTITLE_MEMORY_H
#define UB_SUBTITLE_MEMORY_H
#include "features/subtitles/model/sync_offset.h"
#include "features/subtitles/model/bdplay_wire.h"   /* the paths, the kinds and the deltas of bdplay's facts */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UB_SUB_MEMORY_NAME "ub820_subtitles.cfg"
#define UB_SUB_MEMORY_MAX 200u
#define UB_SUB_MEMORY_LINE 320u
#define PREF_STABLE_SAMPLES 3u
#define SAVE_DEBOUNCE_MS 5000ull   /* the SUBMEM domain's debounce of learned facts */

/* ---- play_dat observation (no I/O) ----------------------------------------
 * Armed only after this playback's own start write (base = the bytes it
 * stored) or, when the engine already ran without it, from the first stable
 * reading. A stock reset is never taken for a choice:
 *   - byte5 0: dispsrv eject/mode resets (all bytes 0) or subtitles off;
 *   - byte0 and byte1 both 0 at once while byte0 was a far value or byte1
 *     was set: apl_bdv's discEjectAck clears exactly these two.
 * Other changes count per field once they stay the same for
 * PREF_STABLE_SAMPLES stable readings with the engine loaded. */
enum { PREF_POSITION=0, PREF_SIZE=2, PREF_SYNC=3, PREF_CODE=4 };
struct prefs_obs {
 int armed,have_prev;
 unsigned char base[8],prev[8];
 unsigned char cand[5];unsigned count[5];
};
static void prefs_disarm(struct prefs_obs *o){memset(o,0,sizeof *o);}
static void prefs_arm(struct prefs_obs *o,const unsigned char bytes[8]){
 memset(o,0,sizeof *o);o->armed=1;memcpy(o->base,bytes,8);memcpy(o->prev,bytes,8);o->have_prev=1;
}
static void prefs_forget_candidates(struct prefs_obs *o){memset(o->count,0,sizeof o->count);}
static int prefs_stock_reset(const struct prefs_obs *o,const unsigned char s[8]){
 int previous=(signed char)o->prev[0];
 if(!s[5])return 1;
 return o->have_prev&&!s[0]&&!s[1]&&o->prev[0]&&(previous>1||previous<-1||o->prev[1]);
}
static int prefs_value_ok(unsigned field,unsigned char raw){
 signed char v=(signed char)raw;
 switch(field){
 case PREF_POSITION:return v>=-32&&v<=32;
 case PREF_SIZE:return raw<=2;
 case PREF_SYNC:return v>=-30&&v<=30;
 case PREF_CODE:return raw<=1;
 }
 return 0;
}
/* A field that changed for good (prefs_sample) is a choice to save only when it differs from the value in effect
 * (current: the module's own key): bdplay's controller writes the file's pair back at the viewer's On (the
 * player's own stood there while Off), and the value it writes is the one in effect, no choice. */
static int prefs_is_choice(unsigned field,unsigned char raw,int current){
 int v=field==PREF_POSITION?(signed char)raw:raw;
 return prefs_value_ok(field,raw)&&v!=current;
}
/* One stable reading. Returns a mask (1<<field) of fields that changed for
 * good; their new values are in o->base. */
static unsigned prefs_sample(struct prefs_obs *o,const unsigned char s[8],int loaded){
 static const unsigned fields[]={PREF_POSITION,PREF_SIZE,PREF_SYNC,PREF_CODE};
 unsigned changed=0;
 if(!o->armed)return 0;
 if(!loaded||prefs_stock_reset(o,s)){
  if(loaded)memcpy(o->base,s,8); /* a reset is the new reference, never a choice */
  prefs_forget_candidates(o);memcpy(o->prev,s,8);o->have_prev=1;return 0;
 }
 o->base[1]=s[1];o->base[5]=s[5];o->base[6]=s[6];o->base[7]=s[7];
 for(unsigned k=0;k<sizeof fields/sizeof *fields;k++){
  unsigned f=fields[k];
  if(s[f]==o->base[f]){o->count[f]=0;continue;}
  if(o->count[f]&&o->cand[f]==s[f])o->count[f]++;else{o->cand[f]=s[f];o->count[f]=1;}
  if(o->count[f]>=PREF_STABLE_SAMPLES){
   o->count[f]=0;o->base[f]=s[f];
   if(prefs_value_ok(f,s[f]))changed|=1u<<f;
  }
 }
 memcpy(o->prev,s,8);o->have_prev=1;
 return changed;
}

/* ---- sub/ub820_subtitles.cfg (no I/O) -------------------------------------
 *   last_dir=/mnt/usb/...
 *   disc=<32 hex> <charcode 0|1> <sync -30..30> <path to the end of the line>
 *   disc_sync=<32 hex> <ms -300000..300000>
 *   disc_display=<32 hex> off
 * disc lines are most recent first. disc_display: the external
 * subtitles were left Off on that disc; written only for Off (no line = On), also
 * for a disc with no file (then the only line of its entry). An older Helper drops
 * the unknown line (On again after a downgrade; the file and D stay). Helper's subtitle model: an entry's
 * offset D is in ms, on its own disc_sync
 * line (written right after the disc line, read in any order). Migration
 * (released 0.3.1 wrote only disc=): an entry without disc_sync has
 * D = 1000 * its seconds field; disc_sync wins. The seconds field is still
 * written, as round(D / 1000) clamped to +-30, so an older Helper, which
 * drops the unknown disc_sync line and keeps the disc= entry, still has the
 * nearest whole seconds after a downgrade. The charcode field is written 0
 * and not read (Helper chooses the encoding itself).
 * Untrusted text: anything malformed is skipped and counted. */
#define UB_SUB_MEMORY_HEADER "# UB820 Helper subtitle memory v2"
/* path empty: an entry that keeps only Off (disc_display) */
struct sub_disc { char id[33]; int sync_ms; char path[UB_SUB_PATH_BYTES]; int off; };
struct sub_memory {
 int known;            /* stick content known (read, or listed as absent) */
 unsigned rejected;    /* malformed lines in the last parse */
 char last_dir[UB_SUB_PATH_BYTES];
 unsigned count;
 struct sub_disc disc[UB_SUB_MEMORY_MAX];
};
/* a disc id as text with its NUL: the one grammar of the stick's file and the start-up hint (bdplay_wire.h) */
static int sub_disc_id_ok(const char *s){return ub_disc_id_text_ok(s)&&!s[32];}
/* "<32 hex> " at p into id; 0, else -1. */
static int sub_memory_id(const char *p,char id[33]){
 if(strlen(p)<33||p[32]!=' ')return -1;
 memcpy(id,p,32);id[32]=0;return sub_disc_id_ok(id)?0:-1;
}
/* disc_sync values (and disc_display: ms 1 = off) met during one parse, applied once every disc line is in */
struct sub_sync_line { char id[33]; int ms; };
static int sub_memory_line(struct sub_memory *m,char *line,struct sub_sync_line *syncs,unsigned *nsync,struct sub_sync_line *offs,unsigned *noff){
 if(!strncmp(line,"last_dir=",9)){
  char *p=line+9;
  if(strlen(p)>=UB_SUB_PATH_BYTES||!ub_sub_path_ok(p,strlen(p)+1))return -1;
  memcpy(m->last_dir,p,strlen(p)+1);return 0; /* length checked above */
 }
 if(!strncmp(line,"disc_sync=",10)){
  struct sub_sync_line v;char *p=line+10,*end;long ms;
  if(sub_memory_id(p,v.id))return -1;
  p+=33;ms=strtol(p,&end,10);if(end==p||*end||!ub_sync_valid(ms))return -1;
  for(unsigned i=0;i<*nsync;i++)if(!strcmp(syncs[i].id,v.id))return 0; /* first (newest) wins */
  if(*nsync>=UB_SUB_MEMORY_MAX)return 0;
  v.ms=ub_sync_norm(ms);syncs[(*nsync)++]=v;return 0;
 }
 if(!strncmp(line,"disc_display=",13)){
  struct sub_sync_line v;char *p=line+13;
  if(sub_memory_id(p,v.id))return -1;
  p+=33;if(strcmp(p,"off")&&strcmp(p,"on"))return -1;
  for(unsigned i=0;i<*noff;i++)if(!strcmp(offs[i].id,v.id))return 0; /* first (newest) wins */
  if(*noff>=UB_SUB_MEMORY_MAX)return 0;
  v.ms=!strcmp(p,"off");offs[(*noff)++]=v;return 0;
 }
 if(!strncmp(line,"disc=",5)){
  struct sub_disc d;char *p=line+5,*end;long sync;
  memset(&d,0,sizeof d);
  if(sub_memory_id(p,d.id))return -1;
  p+=33;if(*p!='0'&&*p!='1')return -1;p++;if(*p++!=' ')return -1;
  sync=strtol(p,&end,10);if(end==p||*end!=' '||sync<-30||sync>30)return -1;
  p=end+1;
  if(strlen(p)>=UB_SUB_PATH_BYTES||!ub_sub_file_kept(p,strlen(p)+1))return -1;
  for(unsigned i=0;i<m->count;i++)if(!strcmp(m->disc[i].id,d.id))return 0; /* first (newest) wins */
  if(m->count>=UB_SUB_MEMORY_MAX)return 0;
  d.sync_ms=(int)sync*1000;memcpy(d.path,p,strlen(p)+1);   /* 0.3.1: seconds, until a disc_sync line says ms */
  m->disc[m->count++]=d;return 0;
 }
 return -1;
}
/* Whole file text (NUL-terminated). Lines longer than UB_SUB_MEMORY_LINE
 * are rejected as a whole. A disc_sync line for an id with no disc= line
 * (an entry an older Helper dropped) is ignored. */
static void sub_memory_parse(struct sub_memory *m,const char *text){
 static struct sub_sync_line syncs[UB_SUB_MEMORY_MAX],offs[UB_SUB_MEMORY_MAX];unsigned nsync=0,noff=0;
 const char *p=text;
 m->last_dir[0]=0;m->count=0;m->rejected=0;
 while(*p){
  const char *nl=strchr(p,'\n');size_t n=nl?(size_t)(nl-p):strlen(p);char line[UB_SUB_MEMORY_LINE+1];
  if(n>UB_SUB_MEMORY_LINE)m->rejected++;
  else{
   size_t used=n; /* n still advances p below */
   memcpy(line,p,n);line[n]=0;
   if(used&&line[used-1]=='\r')line[--used]=0;
   if(used&&line[0]!='#'&&sub_memory_line(m,line,syncs,&nsync,offs,&noff))m->rejected++;
  }
  p+=n;if(*p=='\n')p++;
 }
 for(unsigned i=0;i<nsync;i++)for(unsigned j=0;j<m->count;j++)
  if(!strcmp(m->disc[j].id,syncs[i].id)){m->disc[j].sync_ms=syncs[i].ms;break;}
 /* Off for a disc: on its entry, or an entry of its own (no file) */
 for(unsigned i=0;i<noff;i++){
  unsigned j;
  if(!offs[i].ms)continue;
  for(j=0;j<m->count&&strcmp(m->disc[j].id,offs[i].id);j++){}
  if(j==m->count){if(m->count>=UB_SUB_MEMORY_MAX)continue;memset(&m->disc[j],0,sizeof m->disc[j]);memcpy(m->disc[j].id,offs[i].id,33);m->count++;}
  m->disc[j].off=1;
 }
}
/* Bytes written (without NUL), or 0 when the buffer is too small. */
static size_t sub_memory_format(const struct sub_memory *m,char *out,size_t cap){
 size_t used=0;int n;
 n=snprintf(out,cap,"%s\n",UB_SUB_MEMORY_HEADER);if(n<0||(size_t)n>=cap)return 0;used=(size_t)n;
 if(m->last_dir[0]){n=snprintf(out+used,cap-used,"last_dir=%s\n",m->last_dir);if(n<0||(size_t)n>=cap-used)return 0;used+=(size_t)n;}
 for(unsigned i=0;i<m->count&&i<UB_SUB_MEMORY_MAX;i++){
  const struct sub_disc *d=&m->disc[i];
  if(d->path[0]){
   n=snprintf(out+used,cap-used,"disc=%s 0 %d %s\ndisc_sync=%s %d\n",d->id,ub_sync_legacy(d->sync_ms),d->path,d->id,d->sync_ms);
   if(n<0||(size_t)n>=cap-used)return 0;
   used+=(size_t)n;
  }
  if(d->off){
   n=snprintf(out+used,cap-used,"disc_display=%s off\n",d->id);
   if(n<0||(size_t)n>=cap-used)return 0;
   used+=(size_t)n;
  }
 }
 return used;
}
/* ---- disc memory (no I/O) -------------------------------------------------
 * id -> file, D; most recent first, at most UB_SUB_MEMORY_MAX. */
static int sub_memory_find(const struct sub_memory *m,const char *id){
 for(unsigned i=0;i<m->count;i++)if(!strcmp(m->disc[i].id,id))return (int)i;
 return -1;
}
/* Entry i becomes the most recent. 1 when the order changed. */
static int sub_memory_front(struct sub_memory *m,unsigned i){
 struct sub_disc d;
 if(!i||i>=m->count)return 0;
 d=m->disc[i];memmove(&m->disc[1],&m->disc[0],i*sizeof *m->disc);m->disc[0]=d;
 return 1;
}
/* Sets id -> path/D as the most recent entry; the oldest drops out beyond
 * the limit. 1 when anything changed, 0 unchanged, -1 refused. */
static int sub_memory_put(struct sub_memory *m,const char *id,const char *path,int sync_ms){
 struct sub_disc d;int i=sub_memory_find(m,id),changed;
 if(!sub_disc_id_ok(id)||strlen(path)>=UB_SUB_PATH_BYTES||!ub_sub_file_kept(path,strlen(path)+1)||
    !ub_sync_valid(sync_ms))return -1;   /* ub_sub_file_kept: never an older Helper's hidden conversion file */
 sync_ms=ub_sync_norm(sync_ms);
 if(i>=0){
  struct sub_disc *e=&m->disc[i];
  changed=strcmp(e->path,path)||e->sync_ms!=sync_ms;
  memcpy(e->path,path,strlen(path)+1);e->sync_ms=sync_ms;
  return sub_memory_front(m,(unsigned)i)|changed;
 }
 memset(&d,0,sizeof d);memcpy(d.id,id,33);memcpy(d.path,path,strlen(path)+1);d.sync_ms=sync_ms;
 if(m->count<UB_SUB_MEMORY_MAX)m->count++;
 memmove(&m->disc[1],&m->disc[0],(m->count-1)*sizeof *m->disc);m->disc[0]=d;
 return 1;
}
/* A new selection record of this playback. kind 2 (chosen in the browser)
 * stores the file; its D is the one the memory holds for that very file,
 * else 0 (the payload resets D on a change of file); kind 3
 * (the remembered file opened) only moves the entry that has that very file
 * first, never its file or D: a memory read again meanwhile (another stick)
 * may hold another file or none for the disc; kind 1
 * (sub.srt) never creates one. 1 when the memory changed. */
static int disc_learn_selection(struct sub_memory *m,const char *id,unsigned kind,const char *path){
 int i;
 if(!id[0])return 0;
 i=sub_memory_find(m,id);
 if(kind==UB_SUB_KIND_CHOSEN)return sub_memory_put(m,id,path,i>=0&&!strcmp(m->disc[i].path,path)?m->disc[i].sync_ms:0)>0;
 if(kind!=UB_SUB_KIND_REMEMBERED||i<0||strcmp(m->disc[i].path,path))return 0;
 return sub_memory_front(m,(unsigned)i);
}
/* A commit of D for path (the file this playback shows): the disc keeps it,
 * also for a file it had no entry for (an explicit Save; sub.srt included).
 * 1 changed, 0 unchanged, -1 refused. */
static int disc_learn_sync(struct sub_memory *m,const char *id,const char *path,int sync_ms){
 if(!id[0])return -1;
 return sub_memory_put(m,id,path,sync_ms);
}

/* The viewer's On/Off for the disc: Off kept on its entry (one of its own when it
 * has no file), On clears it (an entry with no file and On is dropped). 1 when the memory
 * changed. */
static int disc_learn_display(struct sub_memory *m,const char *id,int on){
 int i;
 if(!id[0]||!sub_disc_id_ok(id))return 0;
 i=sub_memory_find(m,id);
 if(on){
  if(i<0||!m->disc[i].off)return 0;
  m->disc[i].off=0;
  if(!m->disc[i].path[0]){memmove(&m->disc[i],&m->disc[i+1],(m->count-(unsigned)i-1)*sizeof *m->disc);m->count--;}
  return 1;
 }
 if(i>=0){int changed=!m->disc[i].off;m->disc[i].off=1;return sub_memory_front(m,(unsigned)i)|changed;}
 if(m->count<UB_SUB_MEMORY_MAX)m->count++;
 memmove(&m->disc[1],&m->disc[0],(m->count-1)*sizeof *m->disc);
 memset(&m->disc[0],0,sizeof m->disc[0]);memcpy(m->disc[0].id,id,33);m->disc[0].off=1;
 return 1;
}
/* The display a playback of the disc starts with: no entry, or no Off: On. */
static int disc_display_on(const struct sub_memory *m,const char *id){
 int i=id[0]?sub_memory_find(m,id):-1;
 return i<0||!m->disc[i].off;
}
/* ---- this run's unsaved changes (no I/O) -----------------------------------
 * The stick is never written from an earlier read (else a second stick gets the first stick's
 * whole history): every save reads the stick's file again
 * and puts on top of it only what this run changed and no stick has yet, field by field and
 * disc by disc, oldest first, so the newest change ends as the most recent entry. The same
 * pattern as the encodings (module.c enc_compose). A change holds only what the user did, never a
 * value copied from a view of a stick (the view may be another stick's).
 * Fields: FILE the file chosen (its D is resolved in compose against the stick's own file: that
 * file's D when the stick holds the same file for the disc, else 0), SYNC a D the user committed
 * for that file (D belongs to its source file), DISPLAY the viewer's Off or an explicit On that
 * clears a saved Off, ORDER only the entry's recency (a remembered file opened again: never creates
 * an entry the stick does not have). */
enum { SUB_CHG_FILE=1u, SUB_CHG_DISPLAY=2u, SUB_CHG_ORDER=4u, SUB_CHG_SYNC=8u,
       SUB_CHG_SWITCHED=16u };   /* the file changed within this delta: a frozen D is never taken back */
struct sub_change { char id[33]; unsigned fields; char path[UB_SUB_PATH_BYTES]; int sync_ms; int off; };
struct sub_unsaved {
 int last_dir_set; char last_dir[UB_SUB_PATH_BYTES];
 unsigned count; struct sub_change c[UB_SUB_MEMORY_MAX];   /* oldest first */
};
/* The entry of disc id in ram changed in fields: noted with ram's values now, as the newest
 * change (an earlier change of the same disc keeps its other fields). */
static void sub_unsaved_note(struct sub_unsaved *u,const struct sub_memory *ram,const char *id,unsigned fields){
 struct sub_change c;unsigned i;int r;
 if(!id[0]||!sub_disc_id_ok(id)||!fields)return;
 for(i=0;i<u->count&&strcmp(u->c[i].id,id);i++){}
 if(i<u->count){c=u->c[i];memmove(&u->c[i],&u->c[i+1],(u->count-i-1)*sizeof *u->c);u->count--;}
 else{memset(&c,0,sizeof c);memcpy(c.id,id,33);}
 r=sub_memory_find(ram,id);
 if(fields&(SUB_CHG_FILE|SUB_CHG_SYNC)){
  if(r>=0&&ram->disc[r].path[0]){
   /* the same file again keeps a D the user committed for it in this run; another file drops it */
   if((c.fields&SUB_CHG_FILE)&&strcmp(c.path,ram->disc[r].path))c.fields=(c.fields&~SUB_CHG_SYNC)|SUB_CHG_SWITCHED;
   memcpy(c.path,ram->disc[r].path,sizeof c.path);c.fields|=SUB_CHG_FILE;
   if(fields&SUB_CHG_SYNC){c.sync_ms=ram->disc[r].sync_ms;c.fields|=SUB_CHG_SYNC;}
  }
 }
 if(fields&SUB_CHG_DISPLAY){c.off=r>=0&&ram->disc[r].off;c.fields|=SUB_CHG_DISPLAY;}
 c.fields|=fields&SUB_CHG_ORDER;
 if(!c.fields)return;
 if(u->count>=UB_SUB_MEMORY_MAX){memmove(&u->c[0],&u->c[1],(u->count-1)*sizeof *u->c);u->count--;}   /* beyond the memory's own limit the oldest goes */
 u->c[u->count++]=c;
}
static void sub_unsaved_dir(struct sub_unsaved *u,const char *dir){
 u->last_dir_set=1;snprintf(u->last_dir,sizeof u->last_dir,"%s",dir);
}
/* u's changes on top of base (base is older): a disc in both keeps base's fields that u did not
 * change, with u's values for the fields it did, as u's newest; u's folder wins. A flush's frozen
 * changes that did not reach the stick go back under the changes made since. */
static void sub_unsaved_merge(struct sub_unsaved *base,const struct sub_unsaved *u){
 if(u->last_dir_set){base->last_dir_set=1;memcpy(base->last_dir,u->last_dir,sizeof base->last_dir);}
 for(unsigned k=0;k<u->count;k++){
  struct sub_change c=u->c[k];unsigned i;
  for(i=0;i<base->count&&strcmp(base->c[i].id,c.id);i++){}
  if(i<base->count){
   const struct sub_change *o=&base->c[i];
   unsigned of=o->fields;
   if(!(c.fields&SUB_CHG_FILE)&&(of&SUB_CHG_FILE)){memcpy(c.path,o->path,sizeof c.path);c.sync_ms=o->sync_ms;c.fields|=of&(SUB_CHG_FILE|SUB_CHG_SYNC);}
   else if((c.fields&SUB_CHG_FILE)&&!(c.fields&(SUB_CHG_SYNC|SUB_CHG_SWITCHED))&&(of&SUB_CHG_SYNC)&&!strcmp(c.path,o->path)){c.sync_ms=o->sync_ms;c.fields|=SUB_CHG_SYNC;}   /* D stays with its file */
   if(!(c.fields&SUB_CHG_DISPLAY)&&(of&SUB_CHG_DISPLAY))c.off=o->off;
   c.fields|=of&(SUB_CHG_DISPLAY|SUB_CHG_ORDER);
   memmove(&base->c[i],&base->c[i+1],(base->count-i-1)*sizeof *base->c);base->count--;
  }
  if(base->count>=UB_SUB_MEMORY_MAX){memmove(&base->c[0],&base->c[1],(base->count-1)*sizeof *base->c);base->count--;}
  base->c[base->count++]=c;
 }
}
/* out: the stick's file (file) with this run's unsaved changes on top */
static void sub_memory_compose(struct sub_memory *out,const struct sub_memory *file,const struct sub_unsaved *u){
 if(out!=file)*out=*file;
 if(u->last_dir_set)snprintf(out->last_dir,sizeof out->last_dir,"%s",u->last_dir);
 for(unsigned i=0;i<u->count;i++){
  const struct sub_change *c=&u->c[i];int at;
  if(c->fields&SUB_CHG_FILE){
   /* D: the one the user committed, else the stick's own for this very file, else 0 */
   int at0=sub_memory_find(out,c->id);
   int d=(c->fields&SUB_CHG_SYNC)?c->sync_ms:at0>=0&&!strcmp(out->disc[at0].path,c->path)?out->disc[at0].sync_ms:0;
   (void)sub_memory_put(out,c->id,c->path,d);
  }
  if(c->fields&SUB_CHG_DISPLAY)(void)disc_learn_display(out,c->id,!c->off);
  if((at=sub_memory_find(out,c->id))>0)(void)sub_memory_front(out,(unsigned)at);
 }
 out->known=1;
}
/* "/mnt/usb/a/b.srt" -> "/mnt/usb/a". 0, or -1 when the result is no valid folder. */
static int sub_dirname(const char *path,char *out,size_t cap){
 const char *slash=strrchr(path,'/');size_t n;
 if(!slash)return -1;
 n=(size_t)(slash-path);if(n>=cap)return -1;
 memcpy(out,path,n);out[n]=0;
 return ub_sub_path_ok(out,cap)?0:-1;
}

#endif
