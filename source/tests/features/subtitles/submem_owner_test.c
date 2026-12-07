/* engage's SUBMEM and ENCODINGS owners with bdplay's deltas, with
 * Helper, host only. The real owner (features/subtitles/module.c, included whole by the module fixture) is driven exactly
 * as the store drives it (admit_check, the bus admits, admit_apply; the owner's freeze, then covered()
 * once per pending COMMIT in the same call; H6: the job's settlement): the store's own decisions on covered()'s answer are
 * store_core_test's (K9-K16) and submem_cover_test's (K14, the real bus). Cases:
 *   K20/K9   a two-unit COMMIT (SYNC and DISPLAY of one disc): its pairs, covered at the freeze, the job SAVED: clean
 *   K20/K10  a two-unit COMMIT, then a STAGE of one of its units before the freeze: covered() 0 (the commit SUPERSEDED)
 *   K20/K12  a STAGE of a unit between the freeze and compose: the frozen value written, the unit still dirty after SAVED
 *            (I9), the next flush writes the newer value
 *   P2R      the same delta applied twice gives the same record, and the
 *            second application replaces the first's revisions (a commit of the first is no longer covered)
 *   C3       fail closed: an empty or oversized coverage, a pair never staged, a pair evicted from the newest 128: 0
 *   ENC      one unit per key: the newer choice of a key replaces the older's revision, another key's stays
 *   KEPT     SEL or SYNC of a file the memory cannot keep (not .srt/.sup, the hidden conversion file): refused before any
 *            revision or overlay change */
#include "tests/features/subtitles/module_fixture.h"
static const char A[]="0123456789abcdef0123456789abcdef";
static unsigned cases;
/* the owner's freeze and the store's covered() of one pending COMMIT in the same call (H5) */
static uint32_t freeze_covered(uint8_t domain,const struct ub_store_cover *c,unsigned n,int *covered){
 const struct ub_store_domain *d=fx.dom[domain];uint32_t mark=d->freeze(d->user);
 *covered=d->covered(d->user,c,n);
 return mark;
}
static int compose_now(uint8_t domain,uint32_t mark,const char *base){
 const struct ub_store_domain *d=fx.dom[domain];uint32_t used=0;
 int rc=d->compose(d->user,mark,(const uint8_t *)(base?base:""),base?(uint32_t)strlen(base):0u,base?UB_STORE_SRC_TARGET:UB_STORE_SRC_ABSENT,
                   (uint8_t *)composed,sizeof composed-1,&used);
 composed[rc>=0?used:0]=0;return rc;
}
static void k20(void){
 struct ub_store_cover c[UB_STORE_COVER_MAX],c2[UB_STORE_COVER_MAX];unsigned n,n2;uint32_t m;int cov,rc;char want[160];
 /* K9: SYNC and DISPLAY of disc A in one COMMIT: two units, covered at the freeze, SAVED cleans */
 assert(!admit_submem(A,UB_SUBMEM_SYNC|UB_SUBMEM_DISPLAY,0,0,-1500,"/mnt/usb/k/a.srt",0,c,&n)&&n==2&&c[0].unit!=c[1].unit);
 assert(memory.disc[0].sync_ms==-1500&&!disc_display_on(&memory,A)&&ub_ledger_dirty(&mem_ledger,0));
 m=freeze_covered(UB_STORE_D_SUBMEM,c,n,&cov);assert(cov==1);
 assert(!compose_now(UB_STORE_D_SUBMEM,m,0));
 snprintf(want,sizeof want,"disc_sync=%s -1500\ndisc_display=%s off\n",A,A);assert(strstr(composed,want));
 dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);assert(!ub_ledger_dirty(&mem_ledger,0)&&!mem_unsaved.count);cases++;
 /* K10: the same two units committed again, then DISPLAY staged (a viewer's On) before the freeze: not covered */
 assert(!admit_submem(A,UB_SUBMEM_SYNC|UB_SUBMEM_DISPLAY,0,1,-1200,"/mnt/usb/k/a.srt",0,c,&n)&&n==2);
 assert(!admit_submem(A,UB_SUBMEM_DISPLAY,0,0,0,0,0,c2,&n2)&&n2==1);
 m=freeze_covered(UB_STORE_D_SUBMEM,c,n,&cov);assert(cov==0);
 assert(fx.dom[UB_STORE_D_SUBMEM]->covered(0,c2,n2)==1);                       /* the newer stage itself is */
 assert(!compose_now(UB_STORE_D_SUBMEM,m,0));
 snprintf(want,sizeof want,"disc_sync=%s -1200\ndisc_display=%s off\n",A,A);assert(strstr(composed,want));   /* the newest values */
 dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);assert(!ub_ledger_dirty(&mem_ledger,0));cases++;
 /* K12: COMMIT of D, frozen and covered; a newer D staged before compose: the frozen D is written, the unit stays
  * dirty after SAVED (I9), the next flush writes the newer D */
 assert(!admit_submem(A,UB_SUBMEM_SYNC,0,0,900,"/mnt/usb/k/a.srt",0,c,&n)&&n==1);
 m=freeze_covered(UB_STORE_D_SUBMEM,c,n,&cov);assert(cov==1);
 assert(!admit_submem(A,UB_SUBMEM_SYNC,0,0,1800,"/mnt/usb/k/a.srt",0,c2,&n2)&&n2==1&&c2[0].unit==c[0].unit&&c2[0].revision!=c[0].revision);
 assert(!compose_now(UB_STORE_D_SUBMEM,m,0));snprintf(want,sizeof want,"disc_sync=%s 900\n",A);assert(strstr(composed,want));
 dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);assert(ub_ledger_dirty(&mem_ledger,0)&&mem_unsaved.count==1);   /* I9 */
 m=fx.dom[UB_STORE_D_SUBMEM]->freeze(0);rc=compose_now(UB_STORE_D_SUBMEM,m,0);assert(!rc);
 snprintf(want,sizeof want,"disc_sync=%s 1800\n",A);assert(strstr(composed,want));
 dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);assert(!ub_ledger_dirty(&mem_ledger,0));cases++;
}
static void replay(void){
 static struct sub_memory before;struct ub_store_cover c[UB_STORE_COVER_MAX],c2[UB_STORE_COVER_MAX];unsigned n,n2;uint32_t m;int rc;
 /* the facts of one playback (a chosen file and its folder, D for it, Off), then the same delta again: one record */
 assert(!admit_submem(A,UB_SUBMEM_SEL|UB_SUBMEM_SYNC|UB_SUBMEM_DISPLAY|UB_SUBMEM_LAST_DIR,UB_SUB_KIND_CHOSEN,0,2500,"/mnt/usb/p/b.srt","/mnt/usb/p",c,&n)&&n==3);
 before=memory;
 assert(!admit_submem(A,UB_SUBMEM_SEL|UB_SUBMEM_SYNC|UB_SUBMEM_DISPLAY|UB_SUBMEM_LAST_DIR,UB_SUB_KIND_CHOSEN,0,2500,"/mnt/usb/p/b.srt","/mnt/usb/p",c2,&n2)&&n2==3);
 assert(!memcmp(&before,&memory,sizeof before));
 assert(fx.dom[UB_STORE_D_SUBMEM]->covered(0,c,n)==0&&fx.dom[UB_STORE_D_SUBMEM]->covered(0,c2,n2)==1);   /* the first's revisions replaced */
 /* a part of it again (the selection alone, as a stage merged before a SYNC was learned): the same file keeps its D */
 assert(!admit_submem(A,UB_SUBMEM_SEL,UB_SUB_KIND_CHOSEN,0,0,"/mnt/usb/p/b.srt",0,c2,&n2)&&n2==1);
 assert(!memcmp(&before,&memory,sizeof before)&&memory.disc[0].sync_ms==2500);
 /* the REMEMBERED file's recency, twice: the same order */
 assert(!admit_submem(A,UB_SUBMEM_SEL,UB_SUB_KIND_REMEMBERED,0,0,"/mnt/usb/p/b.srt",0,c,&n)&&n==1);before=memory;
 assert(!admit_submem(A,UB_SUBMEM_SEL,UB_SUB_KIND_REMEMBERED,0,0,"/mnt/usb/p/b.srt",0,c,&n));assert(!memcmp(&before,&memory,sizeof before));
 m=fx.dom[UB_STORE_D_SUBMEM]->freeze(0);rc=compose_now(UB_STORE_D_SUBMEM,m,0);assert(!rc&&strstr(composed,"last_dir=/mnt/usb/p\n"));
 dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);cases++;
}
static void fail_closed(void){
 struct ub_store_cover c[UB_STORE_COVER_MAX+1],first;unsigned n;char id[33];
 const struct ub_store_domain *d=fx.dom[UB_STORE_D_SUBMEM];
 assert(!admit_submem(A,UB_SUBMEM_DISPLAY,0,1,0,0,0,c,&n)&&n==1);first=c[0];
 assert(d->covered(0,c,0)==0&&d->covered(0,c,UB_STORE_COVER_MAX+1)==0);            /* no coverage, too many pairs */
 c[1]=c[0];c[1].unit^=0x5a5a5a5au;assert(d->covered(0,c,2)==0);                      /* a unit never staged */
 c[1]=c[0];c[1].revision+=1u;assert(d->covered(0,c,2)==0);                           /* a revision it never had */
 for(unsigned i=0;i<REV_UNITS;i++){   /* 128 other units staged since: the first evicted (the least recently staged) */
  struct ub_store_cover x[UB_STORE_COVER_MAX];unsigned k;
  snprintf(id,sizeof id,"%032x",i+1u);assert(!admit_submem(id,UB_SUBMEM_DISPLAY,0,1,0,0,0,x,&k));
 }
 assert(d->covered(0,&first,1)==0);cases++;
 {uint32_t m=d->freeze(0);assert(compose_now(UB_STORE_D_SUBMEM,m,0)>=0);dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);}
}
static void encodings_units(void){
 struct ub_store_cover a[UB_STORE_COVER_MAX],b[UB_STORE_COVER_MAX],a2[UB_STORE_COVER_MAX];unsigned char k1[32],k2[32];
 const struct ub_store_domain *d=fx.dom[UB_STORE_D_ENCODINGS];uint32_t m;
 memset(k1,0x41,32);memset(k2,0x42,32);
 assert(!fact_enc(k1,UB_ST_ENC_CP1250,0,a)&&!fact_enc(k2,UB_ST_ENC_CP1251,0,b)&&a[0].unit!=b[0].unit);
 assert(d->covered(0,a,1)==1&&d->covered(0,b,1)==1);
 assert(!fact_enc(k1,UB_ST_ENC_CP1252,0,a2)&&d->covered(0,a,1)==0&&d->covered(0,a2,1)==1&&d->covered(0,b,1)==1);
 assert(lookup_enc(k1,1)==UB_ST_ENC_CP1252&&lookup_enc(k2,0)==UB_ST_ENC_CP1251);
 m=d->freeze(0);assert(compose_now(UB_STORE_D_ENCODINGS,m,0)>=0);dom_settle(UB_STORE_D_ENCODINGS,m,UB_STORE_SAVED,0);
 cases++;
}
static void kept(void){
 struct ub_store_cover c[UB_STORE_COVER_MAX];unsigned n,before=mem_unsaved.count;int dirty=ub_ledger_dirty(&mem_ledger,0);
 assert(admit_submem(A,UB_SUBMEM_SYNC,0,0,1500,"/mnt/usb/sub/film.txt",0,c,&n)==UB_STORE_R_DELTA);
 assert(admit_submem(A,UB_SUBMEM_SEL,UB_SUB_KIND_CHOSEN,0,0,"/mnt/usb/sub/film.txt",0,c,&n)==UB_STORE_R_DELTA);
 assert(admit_submem(A,UB_SUBMEM_SEL,UB_SUB_KIND_CHOSEN,0,0,"/mnt/usb/sub/.ub820_fallback.srt",0,c,&n)==UB_STORE_R_DELTA);
 assert(mem_unsaved.count==before&&ub_ledger_dirty(&mem_ledger,0)==dirty);
 assert(!admit_submem(A,UB_SUBMEM_SYNC,0,0,1500,"/mnt/usb/sub/film.SUP",0,c,&n)&&n>=1);   /* a kept one still is */
 {const struct ub_store_domain *d=fx.dom[UB_STORE_D_SUBMEM];uint32_t m=d->freeze(0);assert(compose_now(UB_STORE_D_SUBMEM,m,0)>=0);dom_settle(UB_STORE_D_SUBMEM,m,UB_STORE_SAVED,0);}
 cases++;
}
int main(void){
 fx_reset();fx.write_enabled=1;fx.status.media_gen=1;memory_start();enc_start();
 assert(fx.dom[UB_STORE_D_SUBMEM]&&fx.dom[UB_STORE_D_ENCODINGS]);
 dom_view(UB_STORE_D_SUBMEM,0);dom_view(UB_STORE_D_ENCODINGS,0);   /* both read: absent on the stick */
 k20();replay();fail_closed();encodings_units();kept();
 printf("submem_owner_test passed: %u cases; K20 (K9 two units covered and SAVED, K10 a unit restaged before the freeze: not covered, "
        "K12 a stage between the freeze and compose: the frozen value written, still dirty, the newer next), P2R (a delta twice: one record, "
        "the newer revisions), fail closed (no or too many pairs, a unit or revision never staged, an evicted unit), ENCODINGS one unit per key, KEPT (an unkept file refused before any revision)\n",cases);
 return 0;
}
