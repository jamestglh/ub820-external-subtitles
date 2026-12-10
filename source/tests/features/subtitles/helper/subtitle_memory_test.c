/* Helper-side subtitle memory without I/O: play_dat observation (arming,
 * stock resets A/B/C, manual zero values, stability, ranges), the memory
 * file (parse, format, merge, untrusted lines), the folder of a chosen file,
 * and the RAM record validators (saving is the SUBMEM store domain). */
#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "features/subtitles/helper/subtitle_memory.h"

static unsigned run(struct prefs_obs *o,const unsigned char s[8],int loaded,unsigned times){
 unsigned mask=0;for(unsigned i=0;i<times;i++)mask|=prefs_sample(o,s,loaded);return mask;
}
static void prefs_tests(unsigned *cases){
 struct prefs_obs o;
 const unsigned char start[8]={(unsigned char)-8,0,0,0,0,1,7,9};
 unsigned char s[8];
 /* not armed: nothing is ever a choice */
 prefs_disarm(&o);memcpy(s,start,8);s[0]=(unsigned char)-16;assert(!run(&o,s,1,5));(*cases)++;
 /* a manual change counts after three stable readings, once */
 prefs_arm(&o,start);memcpy(s,start,8);s[0]=(unsigned char)-16;
 assert(!prefs_sample(&o,s,1)&&!prefs_sample(&o,s,1));
 assert(prefs_sample(&o,s,1)==1u<<PREF_POSITION&&(signed char)o.base[0]==-16);
 assert(!run(&o,s,1,5));(*cases)++;
 /* manual position 0 and sync back to 0 are choices, not resets */
 prefs_arm(&o,start);memcpy(s,start,8);s[0]=(unsigned char)-1;assert(run(&o,s,1,3)==1u<<PREF_POSITION);
 s[0]=0;assert(run(&o,s,1,3)==1u<<PREF_POSITION&&o.base[0]==0);
 s[3]=1;assert(run(&o,s,1,3)==1u<<PREF_SYNC);s[3]=0;assert(run(&o,s,1,3)==1u<<PREF_SYNC);(*cases)++;
 /* reset A/B (dispsrv: all six bytes 0, byte5 included) is never saved */
 prefs_arm(&o,start);memcpy(s,start,8);s[0]=(unsigned char)-16;prefs_sample(&o,s,1);
 memset(s,0,6);assert(!run(&o,s,1,5));assert(!memcmp(o.base,s,6));(*cases)++;
 /* reset C (apl_bdv discEjectAck: byte0 and byte1) from a far position */
 prefs_arm(&o,start);memcpy(s,start,8);s[0]=0;s[1]=0;assert(!run(&o,s,1,5)&&o.base[0]==0);
 {unsigned char k[8];memcpy(k,start,8);k[0]=(unsigned char)-1;k[1]=(unsigned char)-4;prefs_arm(&o,k);
  memcpy(s,k,8);s[0]=0;s[1]=0;assert(!run(&o,s,1,5));}(*cases)++;
 /* half-written stock series (one field at a time) never accumulates into a save */
 prefs_arm(&o,start);memcpy(s,start,8);s[2]=2;prefs_sample(&o,s,1);s[5]=0;assert(!run(&o,s,1,4));(*cases)++;
 /* engine not loaded / playback ending: pending candidates are dropped */
 prefs_arm(&o,start);memcpy(s,start,8);s[2]=2;prefs_sample(&o,s,1);prefs_sample(&o,s,1);
 assert(!prefs_sample(&o,s,0));assert(!prefs_sample(&o,s,1)&&!prefs_sample(&o,s,1)&&prefs_sample(&o,s,1)==1u<<PREF_SIZE);(*cases)++;
 /* a value that keeps changing is not taken until it settles */
 prefs_arm(&o,start);memcpy(s,start,8);
 for(int v=-9;v>=-14;v--){s[0]=(unsigned char)(signed char)v;assert(!prefs_sample(&o,s,1));}
 assert(run(&o,s,1,2)==1u<<PREF_POSITION&&(signed char)o.base[0]==-14);(*cases)++;
 /* out-of-range values are followed as the reference but not reported */
 prefs_arm(&o,start);memcpy(s,start,8);s[2]=7;assert(!run(&o,s,1,3)&&o.base[2]==7);
 s[0]=(unsigned char)40;assert(!run(&o,s,1,3));
 s[0]=(unsigned char)-32;assert(run(&o,s,1,3)==1u<<PREF_POSITION);
 s[0]=32;assert(run(&o,s,1,3)==1u<<PREF_POSITION);(*cases)++;
 /* two fields at once (position then size within one second) both count */
 prefs_arm(&o,start);memcpy(s,start,8);s[0]=(unsigned char)-10;s[2]=1;assert(run(&o,s,1,3)==((1u<<PREF_POSITION)|(1u<<PREF_SIZE)));(*cases)++;
 /* luminance (byte1), byte5 and bytes 6/7 are never reported */
 prefs_arm(&o,start);memcpy(s,start,8);s[1]=(unsigned char)-4;s[6]=1;s[7]=2;assert(!run(&o,s,1,4));(*cases)++;
 /* External Off and On over a file (bdplay's pair swap, module -8): Off puts the player's 0 back and a step made
  * there (-1) is the disc's own, never a choice; On writes the file's -8 back, which changes for good but is the
  * value in effect: no choice to save. A real step while On still is one. */
 prefs_arm(&o,start);memcpy(s,start,8);
 s[5]=0;s[0]=0;assert(!run(&o,s,1,4));
 s[0]=(unsigned char)-1;assert(!run(&o,s,1,4));
 s[5]=1;assert(!run(&o,s,1,4));
 s[0]=(unsigned char)-8;{unsigned m=run(&o,s,1,3);
  assert(m==1u<<PREF_POSITION&&!prefs_is_choice(PREF_POSITION,o.base[PREF_POSITION],-8));}
 s[0]=(unsigned char)-9;assert(run(&o,s,1,3)==1u<<PREF_POSITION&&prefs_is_choice(PREF_POSITION,o.base[PREF_POSITION],-8));
 assert(!prefs_is_choice(PREF_SIZE,2,2)&&prefs_is_choice(PREF_SIZE,1,2)&&!prefs_is_choice(PREF_SIZE,7,2));(*cases)++;
}
static void memory_tests(unsigned *cases){
 static struct sub_memory m,file;static char out[96*1024];size_t n;char dir[256];
 const char *text=
  "# UB820 Helper subtitle memory v1\r\n"
  "last_dir=/mnt/usb/Filmy i seriale\n"
  "disc=0123456789abcdef0123456789abcdef 1 -2 /mnt/usb/Filmy i seriale/A.srt\n"
  "disc=0123456789abcdef0123456789abcdef 0 0 /mnt/usb/dup.srt\n"          /* duplicate id: newest wins */
  "disc=0123456789ABCDEF0123456789abcdef 0 0 /mnt/usb/x.srt\n"            /* upper-case id */
  "disc=fedcba9876543210fedcba9876543210 2 0 /mnt/usb/x.srt\n"            /* charcode */
  "disc=fedcba9876543210fedcba9876543210 0 31 /mnt/usb/x.srt\n"           /* sync */
  "disc=fedcba9876543210fedcba9876543210 0 0 /mnt/usb/x.txt\n"            /* not .srt */
  "disc=fedcba9876543210fedcba9876543210 0 0 /mnt/usb/../etc/x.srt\n"     /* dot-dot */
  "disc=fedcba9876543210fedcba9876543210 0 0 /tmp/x.srt\n"                /* outside /mnt/usb */
  "last_dir=/mnt/usb/\n"                                                  /* trailing slash */
  "bogus=1\n"
  "\n";
 sub_memory_parse(&m,text);
 assert(!strcmp(m.last_dir,"/mnt/usb/Filmy i seriale")&&m.count==1&&m.rejected==8);
 assert(m.disc[0].sync_ms==-2000&&!strcmp(m.disc[0].path,"/mnt/usb/Filmy i seriale/A.srt"));(*cases)++;
 /* an over-long line is rejected as a whole, the rest still parses */
 {static char big[2048];memset(big,'a',sizeof big);memcpy(big,"last_dir=/mnt/usb/",18);strcpy(big+1000,"\nlast_dir=/mnt/usb/ok\n");
  sub_memory_parse(&m,big);assert(!strcmp(m.last_dir,"/mnt/usb/ok")&&m.rejected==1);}(*cases)++;
 /* format and parse are inverse; the limit is kept */
 memset(&m,0,sizeof m);strcpy(m.last_dir,"/mnt/usb/a");
 for(unsigned i=0;i<UB_SUB_MEMORY_MAX;i++){snprintf(m.disc[i].id,sizeof m.disc[i].id,"%032x",i);m.disc[i].sync_ms=((int)(i%61)-30)*1010;snprintf(m.disc[i].path,sizeof m.disc[i].path,"/mnt/usb/f %u.srt",i);}
 m.count=UB_SUB_MEMORY_MAX;n=sub_memory_format(&m,out,sizeof out);assert(n&&n<sizeof out);
 sub_memory_parse(&file,out);assert(file.count==UB_SUB_MEMORY_MAX&&!file.rejected&&!strcmp(file.last_dir,"/mnt/usb/a"));
 assert(!memcmp(&file.disc[199],&m.disc[199],sizeof m.disc[199]));
 assert(!sub_memory_format(&m,out,64));(*cases)++;
 /* a late read (the stick unreadable at first): this run's changes on top of the file, the
  * file's other entries kept */
 {static struct sub_unsaved u;
  memset(&u,0,sizeof u);memset(&m,0,sizeof m);
  sub_unsaved_dir(&u,"/mnt/usb/run");
  assert(sub_memory_put(&m,"0123456789abcdef0123456789abcdef","/mnt/usb/run.srt",0)==1);sub_unsaved_note(&u,&m,"0123456789abcdef0123456789abcdef",SUB_CHG_FILE);
  memset(&file,0,sizeof file);strcpy(file.last_dir,"/mnt/usb/file");file.count=2;
  strcpy(file.disc[0].id,"0123456789abcdef0123456789abcdef");strcpy(file.disc[0].path,"/mnt/usb/old.srt");
  strcpy(file.disc[1].id,"fedcba9876543210fedcba9876543210");strcpy(file.disc[1].path,"/mnt/usb/other.srt");
  sub_memory_compose(&m,&file,&u);assert(m.known&&!strcmp(m.last_dir,"/mnt/usb/run")&&m.count==2&&!strcmp(m.disc[0].path,"/mnt/usb/run.srt")&&!strcmp(m.disc[1].path,"/mnt/usb/other.srt"));
  memset(&u,0,sizeof u);sub_memory_compose(&m,&file,&u);assert(!strcmp(m.last_dir,"/mnt/usb/file")&&!memcmp(m.disc,file.disc,2*sizeof *m.disc));}
 (*cases)++;
 /* folder of a chosen file */
 assert(!sub_dirname("/mnt/usb/Filmy/a.srt",dir,sizeof dir)&&!strcmp(dir,"/mnt/usb/Filmy"));
 assert(!sub_dirname("/mnt/usb/a.srt",dir,sizeof dir)&&!strcmp(dir,"/mnt/usb"));
 assert(sub_dirname("/mnt/a.srt",dir,sizeof dir)&&sub_dirname("a.srt",dir,sizeof dir));(*cases)++;
}
static void record_tests(unsigned *cases){
 /* the disc id's one grammar (the stick's file and the start-up hint, bdplay_wire.h) */
 assert(sub_disc_id_ok("0123456789abcdef0123456789abcdef")&&!sub_disc_id_ok("0123456789ABCDEF0123456789abcdef")&&
        !sub_disc_id_ok("0123456789abcdef0123456789abcdeg")&&!sub_disc_id_ok("0123456789abcdef0123456789abcdef0"));(*cases)++;
 assert(ub_sub_path_ok("/mnt/usb",9)&&!ub_sub_path_ok("/mnt/usbx",10)&&!ub_sub_path_ok("/mnt/usb/a\\b",13)&&!ub_sub_path_ok("/mnt/usb/./a",13));(*cases)++;
}
/* Disc memory: LRU entries, what a selection and a commit teach, D in ms,
 * the 0.3.1 migration and the downgrade approximation. */
static void disc_tests(unsigned *cases){
 static struct sub_memory m,back;static char text[96*1024];
 const char *A="0123456789abcdef0123456789abcdef",*B="fedcba9876543210fedcba9876543210";
 memset(&m,0,sizeof m);
 /* put: new entry first; refused input leaves the memory alone */
 assert(sub_memory_put(&m,A,"/mnt/usb/Filmy/a b.srt",-4000)==1&&m.count==1);
 assert(sub_memory_put(&m,A,"/mnt/usb/Filmy/a b.srt",-4000)==0); /* unchanged */
 assert(sub_memory_put(&m,B,"/mnt/usb/b.srt",0)==1&&m.count==2&&!strcmp(m.disc[0].id,B));
 assert(sub_memory_put(&m,"0123456789ABCDEF0123456789abcdef","/mnt/usb/c.srt",0)==-1); /* upper case id */
 assert(sub_memory_put(&m,A,"/mnt/usb/c.txt",0)==-1&&sub_memory_put(&m,A,"/mnt/usb/../c.srt",0)==-1);
 assert(sub_memory_put(&m,A,"/mnt/usb/c.srt",300001)==-1&&sub_memory_put(&m,A,"/mnt/usb/c.srt",-300001)==-1&&m.count==2);
 assert(sub_memory_put(&m,B,"/mnt/usb/b.srt",1234)==1&&m.disc[0].sync_ms==1230);(*cases)++;   /* 10 ms steps */
 /* front: an existing entry moves first without changing its content */
 assert(sub_memory_front(&m,1)&&!strcmp(m.disc[0].id,A)&&!strcmp(m.disc[1].id,B)&&m.disc[0].sync_ms==-4000);
 assert(!sub_memory_front(&m,0)&&!sub_memory_front(&m,5));
 assert(sub_memory_find(&m,B)==1&&sub_memory_find(&m,"00000000000000000000000000000000")<0);(*cases)++;
 /* LRU: the 201st disc drops the oldest */
 memset(&m,0,sizeof m);
 for(unsigned i=0;i<=UB_SUB_MEMORY_MAX;i++){char id[33],path[64];snprintf(id,sizeof id,"%032x",i);snprintf(path,sizeof path,"/mnt/usb/%u.srt",i);assert(sub_memory_put(&m,id,path,(int)(i*1510u%600001u)-300000)==1);}
 assert(m.count==UB_SUB_MEMORY_MAX&&sub_memory_find(&m,"00000000000000000000000000000000")<0);
 assert(!strcmp(m.disc[0].id,"000000000000000000000000000000c8")&&!strcmp(m.disc[UB_SUB_MEMORY_MAX-1].id,"00000000000000000000000000000001"));
 /* and survives the file round trip in that order, D in ms included */
 {size_t n=sub_memory_format(&m,text,sizeof text);assert(n);sub_memory_parse(&back,text);
  assert(back.count==m.count&&!back.rejected&&!memcmp(back.disc,m.disc,sizeof m.disc[0]*m.count));}(*cases)++;
 /* a chosen file: a new entry with D 0; the same file keeps its D; another file for the disc resets it */
 memset(&m,0,sizeof m);
 assert(disc_learn_selection(&m,A,UB_SUB_KIND_CHOSEN,"/mnt/usb/x.srt")&&m.count==1&&m.disc[0].sync_ms==0);
 assert(disc_learn_sync(&m,A,"/mnt/usb/x.srt",-2340)==1&&m.disc[0].sync_ms==-2340);
 assert(!disc_learn_selection(&m,A,UB_SUB_KIND_CHOSEN,"/mnt/usb/x.srt")&&m.disc[0].sync_ms==-2340); /* same again */
 assert(disc_learn_selection(&m,A,UB_SUB_KIND_CHOSEN,"/mnt/usb/y.srt")&&m.count==1&&!strcmp(m.disc[0].path,"/mnt/usb/y.srt")&&!m.disc[0].sync_ms);(*cases)++;
 /* sub.srt never creates an entry at selection; no disc id, nothing */
 assert(disc_learn_selection(&m,B,UB_SUB_KIND_CHOSEN,"/mnt/usb/z.srt"));
 assert(!disc_learn_selection(&m,"00000000000000000000000000000001",UB_SUB_KIND_DEFAULT,UB_DEFAULT_SRT)&&m.count==2);
 assert(!disc_learn_selection(&m,"",UB_SUB_KIND_CHOSEN,"/mnt/usb/x.srt")&&m.count==2);
 /* the remembered file only moves its entry first (D unchanged) */
 assert(!strcmp(m.disc[0].id,B));
 assert(disc_learn_sync(&m,A,"/mnt/usb/y.srt",120000)==1&&!strcmp(m.disc[0].id,A));
 assert(!sub_memory_front(&m,0)&&sub_memory_front(&m,1)&&!strcmp(m.disc[0].id,B));
 assert(disc_learn_selection(&m,A,UB_SUB_KIND_REMEMBERED,"/mnt/usb/y.srt")&&!strcmp(m.disc[0].id,A)&&m.disc[0].sync_ms==120000);
 assert(!disc_learn_selection(&m,A,UB_SUB_KIND_REMEMBERED,"/mnt/usb/y.srt"));
 /* ... and never its file or D: another file than the entry's, or no entry (the memory read again from
  * another stick meanwhile), changes nothing */
 assert(!disc_learn_selection(&m,A,UB_SUB_KIND_REMEMBERED,"/mnt/usb/other.srt")&&!strcmp(m.disc[0].path,"/mnt/usb/y.srt")&&m.disc[0].sync_ms==120000);
 {unsigned n=m.count;assert(!disc_learn_selection(&m,"00000000000000000000000000000077",UB_SUB_KIND_REMEMBERED,"/mnt/usb/y.srt")&&m.count==n);}
 (*cases)++;
 /* an explicit commit: also for sub.srt and a disc without an entry; no id or an invalid D: refused */
 assert(disc_learn_sync(&m,"00000000000000000000000000000002",UB_DEFAULT_SRT,-300000)==1&&m.disc[0].sync_ms==-300000);
 assert(disc_learn_sync(&m,"",UB_DEFAULT_SRT,10)==-1&&disc_learn_sync(&m,A,"/mnt/usb/y.srt",300010)==-1);(*cases)++;
 /* migration: a 0.3.1 file (disc= only) gives D = 1000 * its seconds */
 sub_memory_parse(&m,"# UB820 Helper subtitle memory v1\n"
  "disc=0123456789abcdef0123456789abcdef 1 -2 /mnt/usb/a.srt\n"
  "disc=fedcba9876543210fedcba9876543210 0 30 /mnt/usb/b.srt\n");
 assert(m.count==2&&!m.rejected&&m.disc[0].sync_ms==-2000&&m.disc[1].sync_ms==30000);(*cases)++;
 /* disc_sync wins, before or after its disc line; newest first; unknown ids ignored; malformed refused */
 sub_memory_parse(&m,
  "disc_sync=fedcba9876543210fedcba9876543210 -125430\n"
  "disc=0123456789abcdef0123456789abcdef 0 3 /mnt/usb/a.srt\n"
  "disc_sync=0123456789abcdef0123456789abcdef 2750\n"
  "disc_sync=0123456789abcdef0123456789abcdef 999\n"            /* older duplicate */
  "disc=fedcba9876543210fedcba9876543210 0 -30 /mnt/usb/b.srt\n"
  "disc_sync=00000000000000000000000000000007 50\n"            /* no entry */
  "disc_sync=0123456789abcdef0123456789abcdef 300001\n"        /* out of range */
  "disc_sync=0123456789abcdef0123456789abcdef 12x\n"           /* not a number */
  "disc_sync=0123456789ABCDEF0123456789abcdef 5\n");           /* upper case id */
 assert(m.count==2&&m.rejected==3&&m.disc[0].sync_ms==2750&&m.disc[1].sync_ms==-125430);(*cases)++;
 /* downgrade: the seconds field is round(D / 1000) clamped to +-30, the charcode 0;
  * 0.3.1's parser (disc= only) still reads every entry */
 memset(&m,0,sizeof m);
 assert(sub_memory_put(&m,A,"/mnt/usb/a.srt",2500)==1&&sub_memory_put(&m,B,"/mnt/usb/b.srt",-125430)==1);
 {size_t n=sub_memory_format(&m,text,sizeof text);assert(n);
  assert(strstr(text,"disc=fedcba9876543210fedcba9876543210 0 -30 /mnt/usb/b.srt\ndisc_sync=fedcba9876543210fedcba9876543210 -125430\n"));
  assert(strstr(text,"disc=0123456789abcdef0123456789abcdef 0 3 /mnt/usb/a.srt\ndisc_sync=0123456789abcdef0123456789abcdef 2500\n"));
  sub_memory_parse(&back,text);assert(back.count==2&&!back.rejected&&back.disc[1].sync_ms==2500);
  /* an older Helper rewrites the file without disc_sync: the next one reads the approximation */
  {char *p,*q;while((p=strstr(text,"disc_sync="))){q=strchr(p,'\n');memmove(p,q+1,strlen(q+1)+1);}}
  sub_memory_parse(&back,text);assert(back.count==2&&back.disc[0].sync_ms==-30000&&back.disc[1].sync_ms==3000);}(*cases)++;
 /* the seconds approximation itself */
 assert(ub_sync_legacy(1499)==1&&ub_sync_legacy(1500)==2&&ub_sync_legacy(-1500)==-2&&ub_sync_legacy(-499)==0&&ub_sync_legacy(300000)==30&&ub_sync_legacy(-30499)==-30);(*cases)++;
}
/* the external subtitles' On/Off per disc */
static void display_tests(unsigned *cases){
 static struct sub_memory m,back;static char text[64*1024];
 const char *A="0123456789abcdef0123456789abcdef",*B="fedcba9876543210fedcba9876543210",*C="00000000000000000000000000000003";
 /* an older file (no disc_display line): every disc On; a disc with no entry: On */
 sub_memory_parse(&m,"# UB820 Helper subtitle memory v2\ndisc=0123456789abcdef0123456789abcdef 0 1 /mnt/usb/a.srt\ndisc_sync=0123456789abcdef0123456789abcdef 1200\n");
 assert(m.count==1&&!m.rejected&&!m.disc[0].off&&disc_display_on(&m,A)&&disc_display_on(&m,B)&&disc_display_on(&m,""));(*cases)++;
 /* Off on a disc with a file, Off on a disc with none (an entry of its own, no file to open) */
 assert(disc_learn_display(&m,A,0)==1&&m.disc[0].off&&!disc_display_on(&m,A));
 assert(disc_learn_display(&m,A,0)==0);   /* unchanged */
 assert(disc_learn_display(&m,B,0)==1&&m.count==2&&!strcmp(m.disc[0].id,B)&&!m.disc[0].path[0]&&!disc_display_on(&m,B));
 assert(disc_learn_display(&m,C,1)==0&&m.count==2);   /* On for a disc with no entry: nothing kept */
 assert(disc_learn_display(&m,"",0)==0&&disc_learn_display(&m,"xyz",0)==0);(*cases)++;
 /* written and read back: only Off is written; the file-less entry has only its disc_display line */
 {size_t n=sub_memory_format(&m,text,sizeof text);assert(n);
  assert(strstr(text,"disc_display=fedcba9876543210fedcba9876543210 off\n")&&!strstr(text,"disc=fedcba9876543210fedcba9876543210"));
  assert(strstr(text,"disc=0123456789abcdef0123456789abcdef 0 1 /mnt/usb/a.srt\ndisc_sync=0123456789abcdef0123456789abcdef 1200\ndisc_display=0123456789abcdef0123456789abcdef off\n"));
  sub_memory_parse(&back,text);assert(back.count==2&&!back.rejected&&!disc_display_on(&back,A)&&!disc_display_on(&back,B));
  assert(back.disc[sub_memory_find(&back,A)].sync_ms==1200&&!strcmp(back.disc[sub_memory_find(&back,A)].path,"/mnt/usb/a.srt"));
  /* a downgrade: an older Helper drops the line it does not know: On, the file and D stay */
  {char *p,*q;while((p=strstr(text,"disc_display="))){q=strchr(p,'\n');memmove(p,q+1,strlen(q+1)+1);}}
  sub_memory_parse(&back,text);assert(back.count==1&&disc_display_on(&back,A)&&back.disc[0].sync_ms==1200);}(*cases)++;
 /* On clears it: the file-less entry goes, the entry with a file keeps its file and D */
 assert(disc_learn_display(&m,B,1)==1&&m.count==1&&sub_memory_find(&m,B)<0);
 assert(disc_learn_display(&m,A,1)==1&&disc_display_on(&m,A)&&m.count==1&&m.disc[0].sync_ms==1200);(*cases)++;
 /* an explicit choice for a disc that has only Off keeps the Off on the entry (the payload
  * reports the On of that choice separately) and gains the file */
 assert(disc_learn_display(&m,C,0)==1&&disc_learn_selection(&m,C,UB_SUB_KIND_CHOSEN,"/mnt/usb/c.srt")==1);
 {int i=sub_memory_find(&m,C);assert(i>=0&&!strcmp(m.disc[i].path,"/mnt/usb/c.srt")&&m.disc[i].off);}
 assert(disc_learn_display(&m,C,1)==1&&disc_display_on(&m,C));(*cases)++;
}
/* A second stick: only this run's changes, field by field and
 * disc by disc, go on top of the stick's own file; nothing else of RAM's history does */
static void second_stick_tests(unsigned *cases){
 static struct sub_memory ram,b,out;static struct sub_unsaved u;
 static const char X[]="0123456789abcdef0123456789abcdef",Y[]="fedcba9876543210fedcba9876543210",
                   Z[]="00000000000000000000000000000abc",W[]="000000000000000000000000000000ff";
 static char text[8192];
 memset(&ram,0,sizeof ram);memset(&u,0,sizeof u);
 /* stick A's entries in RAM: X (file, D 100), Z, W (Off, file) */
 assert(sub_memory_put(&ram,W,"/mnt/usb/a/w.srt",0)==1&&disc_learn_display(&ram,W,0)==1);
 assert(sub_memory_put(&ram,Z,"/mnt/usb/a/z.srt",0)==1&&sub_memory_put(&ram,X,"/mnt/usb/a/x.srt",100)==1);
 /* this run: X Off; W On (clears its saved Off); Z's remembered file opened again (order only) */
 assert(disc_learn_display(&ram,X,0)==1);sub_unsaved_note(&u,&ram,X,SUB_CHG_DISPLAY);
 assert(disc_learn_display(&ram,W,1)==1);sub_unsaved_note(&u,&ram,W,SUB_CHG_DISPLAY);
 assert(sub_memory_front(&ram,(unsigned)sub_memory_find(&ram,Z)));sub_unsaved_note(&u,&ram,Z,SUB_CHG_ORDER);
 /* stick B: Y only on B, X with B's own file and D, W with B's Off */
 sub_memory_parse(&b,"disc=fedcba9876543210fedcba9876543210 0 0 /mnt/usb/b/y.srt\n"
  "disc=0123456789abcdef0123456789abcdef 0 0 /mnt/usb/b/x2.srt\ndisc_sync=0123456789abcdef0123456789abcdef 300\n"
  "disc=000000000000000000000000000000ff 0 0 /mnt/usb/b/w.srt\ndisc_display=000000000000000000000000000000ff off\n");
 assert(b.count==3&&!b.rejected);
 sub_memory_compose(&out,&b,&u);
 assert(out.count==3&&sub_memory_find(&out,Z)<0);                                               /* A's Z never reaches B */
 {int x=sub_memory_find(&out,X),y=sub_memory_find(&out,Y),w=sub_memory_find(&out,W);
  assert(x>=0&&!strcmp(out.disc[x].path,"/mnt/usb/b/x2.srt")&&out.disc[x].sync_ms==300&&out.disc[x].off);   /* B's file and D, this run's Off */
  assert(y>=0&&!strcmp(out.disc[y].path,"/mnt/usb/b/y.srt")&&!out.disc[y].off);
  assert(w>=0&&!strcmp(out.disc[w].path,"/mnt/usb/b/w.srt")&&!out.disc[w].off);                 /* the explicit On cleared B's Off */
  assert(w==0&&x==1);}                                                                           /* newest change first */
 (*cases)++;
 /* a new file for a disc carries its own D (D belongs to its file); a later Off of the same
  * disc keeps that file change; a disc only in this run's changes joins B */
 assert(disc_learn_selection(&ram,X,UB_SUB_KIND_CHOSEN,"/mnt/usb/a/new.srt")==1);sub_unsaved_note(&u,&ram,X,SUB_CHG_FILE);
 assert(disc_learn_sync(&ram,X,"/mnt/usb/a/new.srt",-400)==1);sub_unsaved_note(&u,&ram,X,SUB_CHG_FILE|SUB_CHG_SYNC);
 assert(disc_learn_display(&ram,Y,0)==1);sub_unsaved_note(&u,&ram,Y,SUB_CHG_DISPLAY);
 sub_memory_compose(&out,&b,&u);
 {int x=sub_memory_find(&out,X),y=sub_memory_find(&out,Y);
  assert(x>=0&&!strcmp(out.disc[x].path,"/mnt/usb/a/new.srt")&&out.disc[x].sync_ms==-400&&out.disc[x].off);
  assert(y==0&&!strcmp(out.disc[y].path,"/mnt/usb/b/y.srt")&&out.disc[y].off);}
 assert(sub_memory_format(&out,text,sizeof text)&&!strstr(text,"z.srt"));
 /* an empty stick (absent file) gets only this run's changes */
 memset(&b,0,sizeof b);sub_memory_compose(&out,&b,&u);
 assert(out.count==2&&sub_memory_find(&out,Z)<0&&sub_memory_find(&out,W)<0&&!out.disc[sub_memory_find(&out,Y)].path[0]);   /* X and an Off-only Y; Z order-only and W's On create nothing */
 (*cases)++;
}
/* a chosen file's change carries no D copied from a view (the view
 * may be another stick's); compose resolves D against the stick's own file, so A's D never reaches B;
 * a D the user committed stays with its file */
static void delta_tests(unsigned *cases){
 static struct sub_memory ram,b,out;struct sub_unsaved u;int x;
 const char *X="0123456789abcdef0123456789abcdef";
 memset(&ram,0,sizeof ram);memset(&u,0,sizeof u);
 sub_memory_parse(&ram,"disc=0123456789abcdef0123456789abcdef 0 0 /mnt/usb/a/p.srt\ndisc_sync=0123456789abcdef0123456789abcdef -500\n"
  "disc=fedcba9876543210fedcba9876543210 0 0 /mnt/usb/a/q.srt\n");                              /* stick A's view, X second */
 assert(sub_memory_front(&ram,0)==0);
 assert(disc_learn_selection(&ram,X,UB_SUB_KIND_CHOSEN,"/mnt/usb/a/p.srt")>=0);sub_unsaved_note(&u,&ram,X,SUB_CHG_FILE);
 assert(u.count==1&&(u.c[0].fields&SUB_CHG_FILE)&&!(u.c[0].fields&SUB_CHG_SYNC));
 memset(&b,0,sizeof b);sub_memory_parse(&b,"disc=0123456789abcdef0123456789abcdef 0 0 /mnt/usb/a/p.srt\ndisc_sync=0123456789abcdef0123456789abcdef 200\n");
 sub_memory_compose(&out,&b,&u);x=sub_memory_find(&out,X);
 assert(x>=0&&!strcmp(out.disc[x].path,"/mnt/usb/a/p.srt")&&out.disc[x].sync_ms==200);          /* B's own D, not A's -500 */
 memset(&b,0,sizeof b);sub_memory_parse(&b,"disc=0123456789abcdef0123456789abcdef 0 0 /mnt/usb/b/other.srt\ndisc_sync=0123456789abcdef0123456789abcdef 200\n");
 sub_memory_compose(&out,&b,&u);x=sub_memory_find(&out,X);
 assert(x>=0&&!strcmp(out.disc[x].path,"/mnt/usb/a/p.srt")&&out.disc[x].sync_ms==0);            /* another file there: D 0 */
 /* the user's own D for that file stays with it, also after the same file is chosen again */
 assert(disc_learn_sync(&ram,X,"/mnt/usb/a/p.srt",-700)==1);sub_unsaved_note(&u,&ram,X,SUB_CHG_FILE|SUB_CHG_SYNC);
 sub_unsaved_note(&u,&ram,X,SUB_CHG_FILE);
 sub_memory_compose(&out,&b,&u);x=sub_memory_find(&out,X);
 assert(x>=0&&out.disc[x].sync_ms==-700);
 /* F.5: X with the user's D frozen into a flush; then Y, then X again (no D); the flush fails: the
  * merge never takes the old D back (the payload reset it at the switch), so B keeps its own */
 {struct sub_unsaved frozen=u,now;static struct sub_memory b2;memset(&now,0,sizeof now);
  assert(disc_learn_selection(&ram,X,UB_SUB_KIND_CHOSEN,"/mnt/usb/a/q2.srt")==1);sub_unsaved_note(&now,&ram,X,SUB_CHG_FILE);
  assert(disc_learn_selection(&ram,X,UB_SUB_KIND_CHOSEN,"/mnt/usb/a/p.srt")==1);sub_unsaved_note(&now,&ram,X,SUB_CHG_FILE);
  sub_unsaved_merge(&frozen,&now);
  memset(&b2,0,sizeof b2);sub_memory_parse(&b2,"disc=0123456789abcdef0123456789abcdef 0 0 /mnt/usb/a/p.srt\ndisc_sync=0123456789abcdef0123456789abcdef 200\n");
  sub_memory_compose(&out,&b2,&frozen);x=sub_memory_find(&out,X);
  assert(x>=0&&!strcmp(out.disc[x].path,"/mnt/usb/a/p.srt")&&out.disc[x].sync_ms==200);}
 (*cases)++;
}
int main(void){
 unsigned cases=0;
 delta_tests(&cases);
 prefs_tests(&cases);memory_tests(&cases);record_tests(&cases);disc_tests(&cases);display_tests(&cases);second_stick_tests(&cases);
 printf("subtitle_memory_test passed: %u cases; arming, stock resets A/B/C, manual zero values, stability and ranges, the pair swap at External Off/On; memory file; scheduling; records (the disc id grammar, sync save); disc LRU, learning, D in ms, 0.3.1 migration and downgrade\n",cases);
 return 0;
}
