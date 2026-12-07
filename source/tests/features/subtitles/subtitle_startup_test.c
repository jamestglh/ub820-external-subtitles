/* The external_subtitles module in engage (features/subtitles/module.c): the SUBMEM and ENCODINGS domains and their
 * owner's admission of bdplay's facts (display, sync, encoding), the start-up hint's composition
 * from the disc memory, and the style. Initial On, the hint's handler, the disc identity and the preference
 * baseline: initial_on_test.c. The module is included whole with its OS and device transport mocked. */
#include "tests/features/subtitles/module_fixture.h"
int main(void){
 struct ub_target t=target();struct ub_part part={0};unsigned cases=0;
 fx_reset();fx.write_enabled=1;fx.status.media_gen=1;memory_start();enc_start();   /* the stick the views come from (gen 1) is in */
 assert(fx.dom[UB_STORE_D_SUBMEM]&&fx.dom[UB_STORE_D_ENCODINGS]);
 /* Disc sessions end normally; their clock must remain eligible next time. */
 assert(!parts[0].guarded && !strcmp(parts[0].process,"apl_bdv"));
 /* The style is in the code from the plan (M4): never a code transaction here. engage writes no play_dat (bdplay's
  * controller is its one Helper writer) and stages no preference at startup. */
 loaded_value=1;engine_step(&part,&t);assert(!style_calls&&!on_writes&&!fx.stages&&!load_events);loaded_value=0;cases++;
 /* precision=0 leaves the precise clock out of apl_bdv's launch plan (the engine's lane follows the hint) */
 assert(precision_plan(&part,0,0)==1);precision=0;assert(!precision_plan(&part,0,0));precision=1;cases++;
 /* Disc memory: a known disc's start-up hint carries its file and starts with its sync (charcode 0); an unknown
  * disc or memory=off starts at 0/UTF-8 (hint_compose: what SYS_BDPLAY_HINT answers). */
 {static const char A[]="0123456789abcdef0123456789abcdef",B[]="fedcba9876543210fedcba9876543210";
  struct ub_bdplay_hint h;
  memset(&memory,0,sizeof memory);
  snprintf(memory.last_dir,sizeof memory.last_dir,"/mnt/usb/Filmy");
  assert(sub_memory_put(&memory,B,"/mnt/usb/b.srt",0)==1&&sub_memory_put(&memory,A,"/mnt/usb/Filmy/a.srt",-5250)==1);
  assert(sub_memory_front(&memory,1)&&!strcmp(memory.disc[0].id,B));
  memory.known=1;mem_view_gen=1;   /* read from the stick that is in */
  disc_insert(A);child_status=0;loaded_value=0;
  t=target();t.born=77;engine_instance(&t);hint_compose(&h,5);
  assert(h.disc_flags==(UB_HINT_D_START_DIR|UB_HINT_D_AUTOLOAD|UB_HINT_D_MEMORY)&&!strcmp(h.start_dir,"/mnt/usb/Filmy"));
  assert(!strcmp(h.autoload,"/mnt/usb/Filmy/a.srt")&&h.sync_ms==-5250&&h.start_sync==-5&&h.start_code==0&&h.start_on==1&&h.life_gen==5);
  assert(!strcmp(h.disc_id,A)&&h.known==(UB_HINT_K_DISC|UB_HINT_K_SUBMEM|UB_HINT_K_CONFIG|UB_HINT_K_BRIGHTNESS)&&h.start_position==disc_style.position&&h.start_size==disc_style.size&&h.precision_on==1);
  assert(h.brightness_percent==(uint32_t)brightness_config);   /* the level bdplay starts with (4.2 bit3; the seed file is gone) */
  assert(!strcmp(disc_cur,A)&&!strcmp(memory.disc[0].id,A)); /* most recent in RAM */
  /* G1: the same memory, but viewed on a stick that is not in any more: the playback
   * starts without the stick's history (no folder, no remembered file); this run's own changes stay */
  {struct sub_memory keep_mem=memory;struct sub_unsaved keep_un=mem_unsaved;uint32_t keep_gen=mem_view_gen;
   memset(&mem_unsaved,0,sizeof mem_unsaved);sub_unsaved_dir(&mem_unsaved,"/mnt/usb/Mine");
   fx.status.media_gen=2;t.born=78;engine_instance(&t);hint_compose(&h,1);
   assert(!(h.disc_flags&UB_HINT_D_AUTOLOAD)&&(h.disc_flags&UB_HINT_D_START_DIR)&&!strcmp(h.start_dir,"/mnt/usb/Mine")&&!memory.known&&!mem_view_gen);
   assert(!(h.known&UB_HINT_K_SUBMEM));
   fx.status.media_gen=1;memory=keep_mem;mem_unsaved=keep_un;mem_view_gen=keep_gen;t.born=77;}
  /* the preference baseline: play_dat as the first poll with loaded = 1 reads it (the controller's start write) */
  memset(dat_bytes,0,8);dat_bytes[0]=(unsigned char)disc_style.position;dat_bytes[3]=(unsigned char)-5;dat_bytes[5]=1;
  loaded_value=1;engine_step(&part,&t);loaded_value=0;
  assert(prefs.armed&&prefs.base[3]==dat_bytes[3]&&!on_writes);cases++;
  /* bdplay's selection fact (STORE_STAGE_SUBMEM): a file chosen for this disc keeps D 0
   * (another file than the one the disc had), the browser's folder with it; the owner stages it (dirty) */
  {static struct sub_memory before;
   assert(!fact_sel(A,UB_SUB_KIND_CHOSEN,"/mnt/usb/Nowe/new.srt","/mnt/usb/Nowe"));
   assert(!strcmp(memory.disc[0].id,A)&&!strcmp(memory.disc[0].path,"/mnt/usb/Nowe/new.srt")&&!memory.disc[0].sync_ms);
   assert(!strcmp(memory.last_dir,"/mnt/usb/Nowe")&&ub_ledger_dirty(&mem_ledger,0));
   /* P2R: the same fact again (a re-stage after LOST) leaves the record as it was */
   before=memory;assert(!fact_sel(A,UB_SUB_KIND_CHOSEN,"/mnt/usb/Nowe/new.srt","/mnt/usb/Nowe"));assert(!memcmp(&before,&memory,sizeof before));
   /* sub.srt opened is no fact of the disc; a disc fact without a disc id: refused before any effect */
   assert(fact_sel(A,UB_SUB_KIND_DEFAULT,UB_DEFAULT_SRT,0)==UB_STORE_R_DELTA&&fact_sel(0,UB_SUB_KIND_CHOSEN,"/mnt/usb/x.srt",0)==UB_STORE_R_DELTA);
   assert(!memcmp(&before,&memory,sizeof before));
   cases++;}
  /* the viewer's Off for this disc is kept and saved; On clears it */
  {assert(!fact_display(A,0)&&!disc_display_on(&memory,A)&&!strcmp(memory.disc[0].path,"/mnt/usb/Nowe/new.srt"));
   assert(!fact_display(A,1)&&disc_display_on(&memory,A));cases++;}
  /* sync: D for the file shown (a row edit's stage or the user's COMMIT: one delta for the owner); a flush writes it,
   * SAVED cleans, NOT_SAVED keeps it for the next flush; out of range, another path's grammar, memory=off: refused
   * before any effect (the producer decides STALE and NO_MEMORY itself, controller_commit_test) */
  {uint32_t m;int rc;
   assert(!fact_sync(A,"/mnt/usb/Nowe/new.srt",-1250)&&!strcmp(memory.disc[0].id,A)&&memory.disc[0].sync_ms==-1250);
   assert(!fact_sync(A,"/mnt/usb/Nowe/new.srt",300000));
   m=dom_flush(UB_STORE_D_SUBMEM,0,&rc);assert(!rc&&strstr(composed,"disc_sync=")&&strstr(composed," 300000\n"));
   dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);
   assert(!ub_ledger_dirty(&mem_ledger,0)&&!mem_unsaved.count&&memory.disc[0].sync_ms==300000);
   assert(!fact_sync(A,"/mnt/usb/Nowe/new.srt",10));
   m=dom_flush(UB_STORE_D_SUBMEM,0,&rc);dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_NOT_SAVED,UB_STORE_W_IO);
   assert(memory.disc[0].sync_ms==10&&ub_ledger_dirty(&mem_ledger,0)&&mem_unsaved.count);   /* the next flush carries it */
   assert(fact_sync(A,"/mnt/usb/Nowe/new.srt",300010)==UB_STORE_R_DELTA&&fact_sync(A,"/tmp/a.srt",0)==UB_STORE_R_DELTA);
   disc_memory=0;assert(fact_sync(A,"/mnt/usb/Nowe/new.srt",20)==UB_STORE_R_DELTA&&memory.disc[0].sync_ms==10);disc_memory=1;
   m=dom_flush(UB_STORE_D_SUBMEM,0,&rc);dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);assert(!ub_ledger_dirty(&mem_ledger,0));
   cases++;}
  /* the encoding chosen per file (encoding_memory.h, W3): kept by the file's key, newest first, in the view and the
   * overlay at once; STORE_GET(ENCODINGS, key) answers the view while current, this run's choices alone when not;
   * a stick that has it already is not written (compose 1); a failed write is carried by the
   * next flush; the flush composes over the stick's file as read (another stick's entries kept); a view lays this
   * run's choices on the stick's file; a choice the file cannot name is refused before any effect */
  {static char stick[8192];char want[128];const char *kab="abababababababababababababababababababababababababababababababab";
   unsigned char key[32],kcd[32];struct ub_store_cover cv[UB_STORE_COVER_MAX];uint32_t m;int rc;
   memset(key,0xab,32);memset(kcd,0xcd,32);
   memset(&encodings,0,sizeof encodings);memset(&enc_unsaved,0,sizeof enc_unsaved);
   assert(lookup_enc(key,1)==-2&&lookup_enc(key,0)==-2);                                            /* never chosen */
   assert(!fact_enc(key,UB_ST_ENC_CP1250,0,cv));
   assert(encodings.count==1&&encodings.e[0].enc==UB_ST_ENC_CP1250&&!memcmp(encodings.e[0].key,key,32)&&enc_unsaved.count==1);
   assert(lookup_enc(key,1)==UB_ST_ENC_CP1250&&lookup_enc(key,0)==UB_ST_ENC_CP1250);
   snprintf(want,sizeof want,"enc=%s cp1250\n",kab);
   m=dom_flush(UB_STORE_D_ENCODINGS,0,&rc);assert(!rc&&strstr(composed,want));keep(stick,sizeof stick);
   assert(lookup_enc(key,0)==UB_ST_ENC_CP1250);                                                     /* frozen: still this run's */
   dom_settle(UB_STORE_D_ENCODINGS,m,UB_STORE_SAVED,0);assert(!enc_unsaved.count&&!ub_ledger_dirty(&enc_ledger,0));
   assert(lookup_enc(key,0)==-2&&lookup_enc(key,1)==UB_ST_ENC_CP1250);                              /* saved: the view's */
   assert(!fact_enc(key,UB_ST_ENC_CP1250,0,cv));                                                    /* the stick has it */
   m=dom_flush(UB_STORE_D_ENCODINGS,stick,&rc);assert(rc==1);dom_settle(UB_STORE_D_ENCODINGS,m,UB_STORE_SAVED,0);
   assert(!fact_enc(key,UB_ENC_AUTO,UB_ENC_SET_ASKED,cv)&&lookup_enc(key,1)==UB_ENC_AUTO);          /* "Not now" */
   m=dom_flush(UB_STORE_D_ENCODINGS,stick,&rc);assert(!rc);dom_settle(UB_STORE_D_ENCODINGS,m,UB_STORE_NOT_SAVED,UB_STORE_W_IO);
   assert(encodings.count==1&&encodings.e[0].enc==UB_ENC_AUTO&&enc_unsaved.count==1&&ub_ledger_dirty(&enc_ledger,0));
   assert(!fact_enc(key,UB_ENC_AUTO,UB_ENC_SET_ASKED,cv));                                          /* the same again: written now */
   m=dom_flush(UB_STORE_D_ENCODINGS,stick,&rc);assert(!rc&&strstr(composed," auto\n"));keep(stick,sizeof stick);
   dom_settle(UB_STORE_D_ENCODINGS,m,UB_STORE_SAVED,0);assert(!enc_unsaved.count);
   /* another stick in /mnt/usb meanwhile: its entries stay, this choice joins them first */
   snprintf(stick,sizeof stick,"%s\nenc=%s koi8-r\n",UB_ENC_MEMORY_HEADER,"cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd");
   assert(!fact_enc(key,UB_ST_ENC_CP1251,0,cv));
   m=dom_flush(UB_STORE_D_ENCODINGS,stick,&rc);assert(!rc);
   snprintf(want,sizeof want,"enc=%s cp1251\n",kab);
   assert(strstr(composed,want)&&strstr(composed,want)<strstr(composed," koi8-r\n"));
   dom_settle(UB_STORE_D_ENCODINGS,m,UB_STORE_SAVED,0);
   dom_view(UB_STORE_D_ENCODINGS,composed);assert(encodings.count==2&&lookup_enc(kcd,1)==UB_ST_ENC_KOI8R);
   assert(!fact_enc(key,UB_ST_ENC_CP1252,0,cv));                                                    /* unreadable: never blind */
   dom_settle(UB_STORE_D_ENCODINGS,0,UB_STORE_NOT_SAVED,UB_STORE_W_IO);                               /* a fence: no job ran */
   assert(encodings.e[0].enc==UB_ST_ENC_CP1252&&enc_unsaved.count==1);                              /* kept in RAM */
   /* G2: the stale notice withdraws the stick's entries from the view; this run's own choice stays */
   {struct ub_store_event ev;memset(&ev,0,sizeof ev);ev.kind=UB_STORE_EV_DOMAIN_VIEWED;ev.domain=UB_STORE_D_ENCODINGS;
    fx_domain_event(UB_STORE_D_ENCODINGS,&ev);
    assert(!encodings.known&&lookup_enc(kcd,1)==-2&&lookup_enc(key,1)==UB_ST_ENC_CP1252&&lookup_enc(key,0)==UB_ST_ENC_CP1252);
    dom_view(UB_STORE_D_ENCODINGS,composed);assert(encodings.known&&lookup_enc(kcd,1)==UB_ST_ENC_KOI8R);}
   {unsigned n=enc_unsaved.count;uint8_t out[8];
    assert(fact_enc(key,63,0,cv)==UB_STORE_R_DELTA&&fact_enc(key,UB_ST_ENC_CP1250,2,cv)==UB_STORE_R_DELTA&&enc_unsaved.count==n);   /* no name, a flag */
    assert(fx.dom[UB_STORE_D_ENCODINGS]->lookup(0,key,31,1,out,sizeof out)==-1);}                     /* a key of another size */
   m=dom_flush(UB_STORE_D_ENCODINGS,0,&rc);dom_settle(UB_STORE_D_ENCODINGS,m,UB_STORE_SAVED,0);
   memset(&encodings,0,sizeof encodings);memset(&enc_unsaved,0,sizeof enc_unsaved);cases++;}
  {snprintf(memory.last_dir,sizeof memory.last_dir,"/mnt/usb/Filmy");memory.known=1;cases++;}
  /* one engine: own by default, and an older modules.cfg's native or
   * shadow means own too, said once */
  assert(text_renderer==UB_TEXT_OWN&&!strcmp(text_renderer_names[UB_TEXT_OWN],"own"));
  text_renderer=UB_TEXT_NATIVE;text_renderer_retire();assert(text_renderer==UB_TEXT_OWN);
  text_renderer=UB_TEXT_SHADOW;text_renderer_retire();assert(text_renderer==UB_TEXT_OWN);cases++;
  /* unknown disc: folder only, stock sync/charcode */
  disc_insert("00000000000000000000000000000001");t=target();t.born=78;engine_instance(&t);hint_compose(&h,1);
  assert(h.disc_flags==(UB_HINT_D_START_DIR|UB_HINT_D_MEMORY)&&!h.autoload[0]&&!h.start_sync&&!h.start_code&&h.start_on==1);
  /* a disc left Off (here one with no file) starts Off: play_dat b5 0, no file handed
   * over; On again: the next playback starts On */
  {static const char D[]="0000000000000000000000000000000d";disc_insert(D);assert(disc_learn_display(&memory,D,0)==1);
   t=target();t.born=85;engine_instance(&t);hint_compose(&h,1);
   assert(!h.start_on&&!(h.disc_flags&UB_HINT_D_AUTOLOAD)&&!h.autoload[0]);
   assert(disc_learn_display(&memory,D,1)==1);t=target();t.born=86;engine_instance(&t);hint_compose(&h,1);assert(h.start_on==1);cases++;}
  /* memory=off: the disc is not even looked up */
  disc_memory=0;disc_insert(A);{int n=disc_lookups;t=target();t.born=79;engine_instance(&t);assert(disc_lookups==n&&!disc_cur[0]);}
  hint_compose(&h,1);assert(h.disc_flags==UB_HINT_D_START_DIR&&!h.disc_id[0]&&!(h.known&UB_HINT_K_DISC));
  /* nothing to hand over: an answer all the same (the controller waits for one), flags 0 */
  memory.last_dir[0]=0;t=target();t.born=80;engine_instance(&t);hint_compose(&h,1);assert(!h.disc_flags&&h.start_on==1);
  disc_memory=1;disc_insert(0);cases++;
  /* Before the store's first view a playback starts from RAM (the entries learnt meanwhile
   * serve); the view lays them on the stick's file. */
  memset(&memory,0,sizeof memory);assert(sub_memory_put(&memory,A,"/mnt/usb/Filmy/a.srt",0)==1);
  memset(&mem_unsaved,0,sizeof mem_unsaved);sub_unsaved_note(&mem_unsaved,&memory,A,SUB_CHG_FILE);   /* learnt while unread */
  disc_insert(A);
  t=target();t.born=81;engine_instance(&t);assert(!memory.known);
  hint_compose(&h,1);assert(h.disc_flags&UB_HINT_D_AUTOLOAD); /* RAM still serves */
  {char text[512];snprintf(text,sizeof text,"%s\ndisc=%s 0 0 /mnt/usb/b.srt\n",UB_SUB_MEMORY_HEADER,B);
   dom_view(UB_STORE_D_SUBMEM,text);}
  assert(memory.known&&memory.count==2&&sub_memory_find(&memory,A)>=0&&sub_memory_find(&memory,B)>=0);
  memset(&mem_unsaved,0,sizeof mem_unsaved);
  disc_insert(0);cases++;}
 /* A second stick:
  * stick A viewed at boot, the viewer's Off learnt for disc X, then stick B in A's place. The
  * flush composes over B as read with only this run's change on top: B's disc Y stays, B's file
  * and D for X stay with X's Off added, and nothing of A's history (its disc Z, its file for X)
  * reaches B. */
 {static const char X[]="0123456789abcdef0123456789abcdef",Y[]="fedcba9876543210fedcba9876543210",Z[]="00000000000000000000000000000abc";
  static char stick_a[1024],stick_b[1024];uint32_t m;int rc;
  memset(&memory,0,sizeof memory);memset(&mem_unsaved,0,sizeof mem_unsaved);
  if(ub_ledger_dirty(&mem_ledger,0)){m=dom_flush(UB_STORE_D_SUBMEM,0,&rc);dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);}
  snprintf(stick_a,sizeof stick_a,"%s\ndisc=%s 0 0 /mnt/usb/a/x.srt\ndisc_sync=%s 100\ndisc=%s 0 0 /mnt/usb/a/z.srt\n",UB_SUB_MEMORY_HEADER,X,X,Z);
  dom_view(UB_STORE_D_SUBMEM,stick_a);assert(memory.known&&memory.count==2&&sub_memory_find(&memory,Z)>=0);   /* stick A */
  disc_memory=1;
  assert(!fact_display(X,0));assert(ub_ledger_dirty(&mem_ledger,0)&&!disc_display_on(&memory,X));
  snprintf(stick_b,sizeof stick_b,"%s\nlast_dir=/mnt/usb/b\ndisc=%s 0 0 /mnt/usb/b/y.srt\ndisc_sync=%s 0\ndisc=%s 0 0 /mnt/usb/b/x2.srt\ndisc_sync=%s 300\n",
           UB_SUB_MEMORY_HEADER,Y,Y,X,X);                                                                               /* stick B */
  m=dom_flush(UB_STORE_D_SUBMEM,stick_b,&rc);assert(!rc);
  {char want[160];
   assert(!strstr(composed,Z)&&!strstr(composed,"/mnt/usb/a/")&&strstr(composed,"last_dir=/mnt/usb/b\n"));
   snprintf(want,sizeof want,"disc=%s 0 0 /mnt/usb/b/y.srt\n",Y);assert(strstr(composed,want));
   snprintf(want,sizeof want,"disc=%s 0 0 /mnt/usb/b/x2.srt\ndisc_sync=%s 300\ndisc_display=%s off\n",X,X,X);assert(strstr(composed,want)==strstr(composed,"disc=")); /* X first */
  }
  dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);assert(!ub_ledger_dirty(&mem_ledger,0)&&!mem_unsaved.count);
  keep(stick_b,sizeof stick_b);dom_view(UB_STORE_D_SUBMEM,stick_b);
  assert(memory.count==2&&!strcmp(memory.disc[0].path,"/mnt/usb/b/x2.srt")&&memory.disc[0].off&&sub_memory_find(&memory,Z)<0);   /* RAM is B's now */
  /* stick B unreadable at the next flush: nothing is written blind, the change stays unsaved */
  assert(!fact_display(X,1));
  m=dom_flush(UB_STORE_D_SUBMEM,stick_b,&rc);dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_NOT_SAVED,UB_STORE_W_IO);
  assert(ub_ledger_dirty(&mem_ledger,0)&&mem_unsaved.count==1);
  m=dom_flush(UB_STORE_D_SUBMEM,stick_b,&rc);assert(!rc&&!strstr(composed,"disc_display=")&&strstr(composed,"/mnt/usb/b/x2.srt"));
  dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);
  /* a choice equal to RAM (stick A: X On) and different on the stick in place (B: X Off) still reaches
   * B; an unchanged stick is not written */
  snprintf(stick_a,sizeof stick_a,"%s\ndisc=%s 0 0 /mnt/usb/a/x.srt\n",UB_SUB_MEMORY_HEADER,X);
  memset(&memory,0,sizeof memory);memset(&mem_unsaved,0,sizeof mem_unsaved);
  dom_view(UB_STORE_D_SUBMEM,stick_a);assert(disc_display_on(&memory,X));
  assert(!fact_display(X,1));assert(ub_ledger_dirty(&mem_ledger,0)&&mem_unsaved.count==1);
  snprintf(stick_b,sizeof stick_b,"%s\ndisc=%s 0 0 /mnt/usb/b/x2.srt\ndisc_display=%s off\n",UB_SUB_MEMORY_HEADER,X,X);
  m=dom_flush(UB_STORE_D_SUBMEM,stick_b,&rc);assert(!rc&&!strstr(composed,"disc_display=")&&strstr(composed,"/mnt/usb/b/x2.srt"));
  dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);keep(stick_b,sizeof stick_b);
  assert(!fact_display(X,1));
  m=dom_flush(UB_STORE_D_SUBMEM,stick_b,&rc);assert(rc==1);                                     /* B has it: not written */
  dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);assert(!ub_ledger_dirty(&mem_ledger,0)&&!mem_unsaved.count);
  memset(&mem_unsaved,0,sizeof mem_unsaved);cases++;}
 /* X frozen into a flush on stick A, Y noted meanwhile, X SAVED on A; then stick B: the
  * next flush carries Y only and keeps B's own X. The same for the encodings. */
 {static const char X[]="0123456789abcdef0123456789abcdef",Y[]="fedcba9876543210fedcba9876543210";
  static char stick_b[512];uint32_t m;int rc;
  memset(&memory,0,sizeof memory);memset(&mem_unsaved,0,sizeof mem_unsaved);memset(&mem_frozen,0,sizeof mem_frozen);
  if(ub_ledger_dirty(&mem_ledger,0)){m=dom_flush(UB_STORE_D_SUBMEM,0,&rc);dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);}
  dom_view(UB_STORE_D_SUBMEM,0);
  disc_memory=1;
  assert(!fact_display(X,0));   /* X Off */
  m=dom_flush(UB_STORE_D_SUBMEM,0,&rc);assert(!rc&&strstr(composed,X)&&!strstr(composed,Y));                                  /* stick A */
  assert(!fact_display(Y,0));  /* Y Off meanwhile */
  dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);assert(ub_ledger_dirty(&mem_ledger,0)&&mem_unsaved.count==1);
  snprintf(stick_b,sizeof stick_b,"%s\ndisc=%s 0 0 /mnt/usb/b/x.srt\n",UB_SUB_MEMORY_HEADER,X);                                 /* stick B: X On */
  m=dom_flush(UB_STORE_D_SUBMEM,stick_b,&rc);assert(!rc);
  {char want[128];snprintf(want,sizeof want,"disc_display=%s off",X);assert(!strstr(composed,want));
   snprintf(want,sizeof want,"disc_display=%s off",Y);assert(strstr(composed,want));}
  /* not saved on B: Y goes back under what came since */
  dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_NOT_SAVED,UB_STORE_W_IO);assert(mem_unsaved.count==1&&!strcmp(mem_unsaved.c[0].id,Y));
  m=dom_flush(UB_STORE_D_SUBMEM,stick_b,&rc);dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);assert(!ub_ledger_dirty(&mem_ledger,0)&&!mem_unsaved.count);
  cases++;}
 /* F.6: X with the user's D frozen into a flush, then Y and X again (a FILE change that switched,
  * no D): a view arriving meanwhile projects the two deltas merged, once, so X starts with the
  * stick's own D for that file (B's +200), never the frozen -700; the same without the stick part */
 {static const char X[]="0123456789abcdef0123456789abcdef";static char stick_b[512];int x;
  memset(&memory,0,sizeof memory);memset(&mem_unsaved,0,sizeof mem_unsaved);memset(&mem_frozen,0,sizeof mem_frozen);
  mem_frozen.count=1;memcpy(mem_frozen.c[0].id,X,33);mem_frozen.c[0].fields=SUB_CHG_FILE|SUB_CHG_SYNC;
  snprintf(mem_frozen.c[0].path,sizeof mem_frozen.c[0].path,"/mnt/usb/a/p.srt");mem_frozen.c[0].sync_ms=-700;
  mem_unsaved.count=1;mem_unsaved.c[0]=mem_frozen.c[0];mem_unsaved.c[0].fields=SUB_CHG_FILE|SUB_CHG_SWITCHED;mem_unsaved.c[0].sync_ms=0;
  snprintf(stick_b,sizeof stick_b,"%s\ndisc=%s 0 0 /mnt/usb/a/p.srt\ndisc_sync=%s 200\n",UB_SUB_MEMORY_HEADER,X,X);
  dom_view(UB_STORE_D_SUBMEM,stick_b);x=sub_memory_find(&memory,X);
  assert(memory.known&&x>=0&&!strcmp(memory.disc[x].path,"/mnt/usb/a/p.srt")&&memory.disc[x].sync_ms==200);
  fx.status.media_gen=2;memory_current();x=sub_memory_find(&memory,X);   /* another stick in now: this run's changes alone */
  assert(!memory.known&&x>=0&&!strcmp(memory.disc[x].path,"/mnt/usb/a/p.srt")&&memory.disc[x].sync_ms==0);
  fx.status.media_gen=1;memset(&memory,0,sizeof memory);memset(&mem_unsaved,0,sizeof mem_unsaved);memset(&mem_frozen,0,sizeof mem_frozen);mem_view_gen=0;
  cases++;}
 {static char stick_b[512];char want[128];uint32_t m;int rc;unsigned char k1b[32];struct ub_store_cover cv[UB_STORE_COVER_MAX];
  const char *k1="1111111111111111111111111111111111111111111111111111111111111111";
  memset(&encodings,0,sizeof encodings);memset(&enc_unsaved,0,sizeof enc_unsaved);memset(&enc_frozen,0,sizeof enc_frozen);
  memset(k1b,0x11,32);assert(!fact_enc(k1b,UB_ST_ENC_CP1250,0,cv));
  m=dom_flush(UB_STORE_D_ENCODINGS,0,&rc);assert(!rc);                                                            /* K1 on stick A */
  {uint8_t k2[32];memset(k2,0x22,32);assert(!fact_enc(k2,UB_ST_ENC_CP1251,0,cv));}                              /* K2 while it runs */
  dom_settle(UB_STORE_D_ENCODINGS,m,UB_STORE_SAVED,0);assert(enc_unsaved.count==1&&!enc_frozen.count);
  snprintf(stick_b,sizeof stick_b,"%s\nenc=%s koi8-r\n",UB_ENC_MEMORY_HEADER,k1);                                  /* B: K1 its own */
  m=dom_flush(UB_STORE_D_ENCODINGS,stick_b,&rc);assert(!rc);
  snprintf(want,sizeof want,"enc=%s koi8-r",k1);assert(strstr(composed,want));
  snprintf(want,sizeof want,"enc=%s cp1250",k1);assert(!strstr(composed,want)&&strstr(composed," cp1251"));
  dom_settle(UB_STORE_D_ENCODINGS,m,UB_STORE_SAVED,0);assert(!enc_unsaved.count&&!ub_ledger_dirty(&enc_ledger,0));
  cases++;}
 printf("subtitle_startup_test passed: %u cases; style from the plan, never a transaction; no play_dat write, no preference save at startup; the precise clock's plan; the hint composed from the disc memory (start folder, remembered file and D, the disc's On/Off, memory=off, another stick); SUBMEM/ENCODINGS domains: bdplay's facts admitted by the owner (idempotent), STORE_GET of an encoding, compose over the stick as read\n",cases);
 return 0;
}
