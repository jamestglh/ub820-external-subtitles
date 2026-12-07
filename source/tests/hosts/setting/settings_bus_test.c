/* apl_setting's link to engage (hosts/setting/settings.c, tests U4 and U7), on
 * settings_tile_test's fixture (the real hooks, the stock UI factories and timer as fixtures, the
 * GDK watches and GLib timers counted). engage itself is not running: the client stays connecting,
 * which is the state a menu opened before engage serves is in.
 *   U4  the adapter starts at the first render or tick, with one timer; the rows are inert (the
 *       Helper rows say nothing is known) before the first snapshot; a choice queued while the link
 *       is down does not outlive the view (process exit with a queued mutation: closed cleanly)
 *   P1  the PAL DVD row after DVD region while offered, no row while not
 *   P2  the Unlock disc controls row after DVD region while offered, no row while not
 *   P3  both offered: PAL DVD, then Unlock disc controls; every row at once fills SUB_ROWS_MAX, and the
 *       rows follow the focus (the focused row always in one of the ROWS slots)
 *   U7  ub_original_ui_tick returning 0 stops a started adapter and closes its client (no GDK watch,
 *       the timer ends at its next call); afterwards neither a tick nor a render starts it again */
#define main settings_tile_main
#include "settings_tile_test.c"
#undef main
#include "tests/platform/log/log_demux.h"

int main(void) {
 unsigned before, ids[SUB_ROWS_MAX];
 struct hm_row r;
 /* U4: nothing before the first render or tick */
 unlink(UB_LOG_FILE);
 reset();
 assert(!adapter_started && !hl.started && !timeouts && !gdk_inputs);
 ub_hook_build_record(rec, panel, SYSTEM_CATEGORY);
 assert(!adapter_started && !timeouts);
 buttons[2] = (Widget)0x1002; ub_hook_render(view, 0, 0, 0);
 assert(adapter_started && hl.started && timeouts == 1);
 before = timeouts;
 for (unsigned i = 0; i < 5; i++) assert(ub_hook_ui_tick(0) == 1);
 assert(timeouts == before);                                         /* one timer */
 /* inert rows before a snapshot: nothing known, the region row says so */
 assert(!hl.model.have_sys && helper_model_row(&hl.model, UB_SYS_O_BD_REGION, &r) == 0 && !r.known);
 assert(sub_rows(ids) == 2 && ids[0] == S_REGION && ids[1] == S_LOG);
 /* P1 PAL DVD: the row after DVD region, Off/On, its list the On/Off list of DVD_PAL, only while the
  * option is offered (an NTSC-only unit); not offered (a unit that plays PAL itself): no row at all */
 {static uint8_t body[UB_SYS_TOPIC_MAX];struct ub_sys_snapshot snap;uint32_t n;unsigned c;
  for(int hidden=0;hidden<2;hidden++){
   memset(&snap,0,sizeof snap);snap.hdr.epoch=7;snap.hdr.log_mode=UB_SYS_LOG_OFF;snap.facts.cpu_effective=0xffu;
   for(unsigned id=1;id<=UB_SYS_O_LAST;id++){
    struct ub_sys_option_rec *o=&snap.opt[id-1];o->id=(uint16_t)id;o->effect=UB_SYS_E_OK;o->requested=-1;o->saved=UB_SYS_SAVED_NONE;
    o->avail=id==UB_SYS_O_BD_REGION||id==UB_SYS_O_DVD_REGION||(id==UB_SYS_O_DVD_PAL&&!hidden);o->value=o->avail?0:-1;
   }
   for(unsigned id=1;id<=UB_SYS_A_LAST;id++){snap.act[id-1].id=(uint16_t)id;snap.act[id-1].saved=UB_SYS_SAVED_NONE;}
   n=ub_sys_topic_put(body,sizeof body,&snap,UB_SYS_O_LAST,UB_SYS_A_LAST);assert(n);
   helper_model_link(&hl.model,1);assert(!helper_model_system(&hl.model,body,n));
   c=sub_rows(ids);
   if(!hidden)assert(c==4&&ids[0]==S_REGION&&ids[1]==S_DVD&&ids[2]==S_PAL&&ids[3]==S_LOG&&!strcmp(hm_onoff_value(&hl.model,UB_SYS_O_DVD_PAL,"Off","Off"),"Off")&&
                     option_of(LIST_PAL)==UB_SYS_O_DVD_PAL&&list_of(LIST_PAL)==HM_LIST_ONOFF);
   if(!hidden){   /* OK on the row opens its On/Off list on Off; OK on On sends DVD_PAL (the view itself is closed) */
    uint32_t t=hl.model.opt[UB_SYS_O_DVD_PAL].ticket;s.selected=2;s.listing=LIST_NONE;
    assert(sub_ok()==1&&s.listing==LIST_PAL&&s.drop_sel==hm_choice_index(HM_LIST_ONOFF,UB_SYS_OFF));
    s.drop_sel=hm_choice_index(HM_LIST_ONOFF,UB_SYS_ON);assert(sub_ok()==1&&s.listing==LIST_NONE&&hl.model.opt[UB_SYS_O_DVD_PAL].ticket!=t);
   }
   else assert(c==3&&ids[0]==S_REGION&&ids[1]==S_DVD&&ids[2]==S_LOG);
  }}
 /* P2 Unlock disc controls: the row after DVD region, Off/On, its list the On/Off list of UOP, only
  * while the option is offered; not offered: no row at all */
 {static uint8_t body[UB_SYS_TOPIC_MAX];struct ub_sys_snapshot snap;uint32_t n;unsigned c;
  for(int hidden=0;hidden<2;hidden++){
   memset(&snap,0,sizeof snap);snap.hdr.epoch=7;snap.hdr.log_mode=UB_SYS_LOG_OFF;snap.facts.cpu_effective=0xffu;
   for(unsigned id=1;id<=UB_SYS_O_LAST;id++){
    struct ub_sys_option_rec *o=&snap.opt[id-1];o->id=(uint16_t)id;o->effect=UB_SYS_E_OK;o->requested=-1;o->saved=UB_SYS_SAVED_NONE;
    o->avail=id==UB_SYS_O_BD_REGION||id==UB_SYS_O_DVD_REGION||(id==UB_SYS_O_UOP&&!hidden);o->value=o->avail?0:-1;
   }
   for(unsigned id=1;id<=UB_SYS_A_LAST;id++){snap.act[id-1].id=(uint16_t)id;snap.act[id-1].saved=UB_SYS_SAVED_NONE;}
   n=ub_sys_topic_put(body,sizeof body,&snap,UB_SYS_O_LAST,UB_SYS_A_LAST);assert(n);
   helper_model_link(&hl.model,1);assert(!helper_model_system(&hl.model,body,n));
   c=sub_rows(ids);
   if(!hidden){
    assert(c==4&&ids[0]==S_REGION&&ids[1]==S_DVD&&ids[2]==S_UOP&&ids[3]==S_LOG&&!strcmp(hm_onoff_value(&hl.model,UB_SYS_O_UOP,"Off","Off"),"Off")&&
           option_of(LIST_UOP)==UB_SYS_O_UOP&&list_of(LIST_UOP)==HM_LIST_ONOFF);
    /* OK on the row opens its On/Off list on Off; OK on On sends UOP */
    uint32_t t=hl.model.opt[UB_SYS_O_UOP].ticket;s.selected=2;s.listing=LIST_NONE;
    assert(sub_ok()==1&&s.listing==LIST_UOP&&s.drop_sel==hm_choice_index(HM_LIST_ONOFF,UB_SYS_OFF));
    s.drop_sel=hm_choice_index(HM_LIST_ONOFF,UB_SYS_ON);assert(sub_ok()==1&&s.listing==LIST_NONE&&hl.model.opt[UB_SYS_O_UOP].ticket!=t);
   }
   else assert(c==3&&ids[0]==S_REGION&&ids[1]==S_DVD&&ids[2]==S_LOG);
  }}
 /* P3 both offered (an NTSC-only unit with both units reachable): PAL DVD, then Unlock disc controls,
  * both right after DVD region; every row of the tile at once is SUB_ROWS_MAX */
 {static uint8_t body[UB_SYS_TOPIC_MAX];struct ub_sys_snapshot snap;uint32_t n;unsigned c;
  memset(&snap,0,sizeof snap);snap.hdr.epoch=8;snap.hdr.log_mode=UB_SYS_LOG_MENU;snap.facts.cpu_effective=0xffu;
  snap.hdr.flags=UB_SYS_F_REMOTE_KEYS|UB_SYS_F_POWER_READY|UB_SYS_F_CPU_ENABLED|UB_SYS_F_SSH_ENABLED;
  for(unsigned id=1;id<=UB_SYS_O_LAST;id++){
   struct ub_sys_option_rec *o=&snap.opt[id-1];o->id=(uint16_t)id;o->effect=UB_SYS_E_OK;o->requested=-1;o->saved=UB_SYS_SAVED_NONE;
   o->avail=1;o->value=0;
  }
  for(unsigned id=1;id<=UB_SYS_A_LAST;id++){snap.act[id-1].id=(uint16_t)id;snap.act[id-1].saved=UB_SYS_SAVED_NONE;}
  n=ub_sys_topic_put(body,sizeof body,&snap,UB_SYS_O_LAST,UB_SYS_A_LAST);assert(n);
  helper_model_link(&hl.model,1);assert(!helper_model_system(&hl.model,body,n));
  c=sub_rows(ids);
  assert(c==SUB_ROWS_MAX&&ids[0]==S_REGION&&ids[1]==S_DVD&&ids[2]==S_PAL&&ids[3]==S_UOP&&ids[4]==S_NETFLIX&&ids[c-1]==S_SAVE);
  /* more rows than slots: they follow the focus. Up from the first row wraps to the last, shown in the
   * last slot (the rows from the second on); Down wraps back to the first slot's row (the fixture's
   * widgets are fakes: the last button text a render sets is the last slot's) */
  s.open=1;s.log_view=0;s.listing=LIST_NONE;s.selected=s.row_first=0;
  assert(sub_up()==1&&s.selected==c-1&&s.row_first==c-ROWS&&!strcmp(last_label,"Save log to USB"));
  assert(sub_down()==1&&s.selected==0&&s.row_first==0&&!strcmp(last_label,"Helper log"));
  for(unsigned k=0;k<c;k++){assert(sub_down()==1&&s.selected-s.row_first<ROWS);}
  s.open=0;
 }
 /* a choice queued while engage does not answer */
 assert(helper_link_set(&hl, UB_SYS_O_BD_REGION, 1) == 0 && hl.model.opt[UB_SYS_O_BD_REGION].ticket);
 /* U7: the view goes (stock tick returns 0): stopped, client closed, nothing left */
 timer_result = 0;
 assert(ub_hook_ui_tick(0) == 0);
 assert(!adapter_started && !hl.started && shutting_down && gdk_inputs == 0);
 assert(timer_fn && timer_fn(timer_arg) == 0);                       /* the timer ends at its next call, touching nothing */
 /* never started again, from a tick or a render */
 timer_result = 1; before = timeouts;
 assert(ub_hook_ui_tick(0) == 1 && !adapter_started && !hl.started);
 ub_hook_render(view, 0, 0, 0);
 assert(!adapter_started && !hl.started && timeouts == before && gdk_inputs == 0);
 assert(ub_test_log_identities(UB_LOG_FILE, "setting", "ui_settings") == 1);   /* its identity line, once */
 puts("settings_bus_test passed (U4 start at first render, one timer, inert rows, a queued choice; P1 the PAL DVD row and P2 the disc-controls row only while offered, P3 both in order; U7 shutdown: stopped, closed, never restarted)");
 return 0;
}
