/* The seams between bdplay's units with every unit compiled as its own
 * translation unit, as the payload compiles them (the white-box tests compile them together through
 * bdplay_units.h; this one links them, so a declaration, a binding or a callback that does not reach the
 * right unit fails here). With Helper, host build and qemu-arm; the firmware's libufs folder calls are fakes
 * that find no stick, and no engine runs (the engines' platforms are unbound, as in the host tests).
 *
 * Cases: S1 startup: the first hook's initialize() binds TEXT's post to the controller (a
 * post, not a callback into the controller): TEXT's post reaches the controller's eventfd. S2 the two clock readers across a generation change (B2):
 * the engines' read follows the current playback, the presenter's read names its own. S3 the Open hook through
 * the life record and the controller's decision: no engine takes the file, 3, the loaded byte left as
 * stock has it. S4 the Draw hook: the engine published by the controller and the clock's mailbox. S5 Set_Attr and
 * Set_DisplayMode through hooks.c's posts to the controller. S6 a request through the controller. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hosts/bdplay/bdplay.h"
#include "hosts/bdplay/sub_state.h"
#include "features/subtitles/model/set_attr_record.h"

#define CHECK(c) do { if (!(c)) { printf("bdplay_seams_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* the firmware's libufs folder calls (io.c): no stick */
int UFS_OpenDir(const char *p, uint32_t *h) { (void)p; (void)h; return -1; }
int UFS_ReadDir(uint32_t h, void *e, void **r) { (void)h; (void)e; (void)r; return -1; }
int UFS_CloseDir(uint32_t h) { (void)h; return 0; }
int UFS_GetMediaInfo(const char *p, void *o) { (void)p; (void)o; return -1; }

/* the units' test entry points (UB_HOST_TEST) */
void ub_test_bind(const struct ub_api *a);
void ub_test_reset(void);
void ub_test_clock_pump(void);
int ub_test_process(const struct ub_sub_req *r, struct ub_sub_state *out);
void ub_test_refresh(struct ub_sub_state *out);
void ub_ctl_test_settings(int32_t rec[5], uint32_t *mask) UB_BD_LOCAL;
void ub_engines_test_post(void) UB_BD_LOCAL;
uint32_t ub_ctl_test_posts(void) UB_BD_LOCAL;
int ub_clock_test_draw(uint32_t out[3]) UB_BD_LOCAL;
uint32_t ub_clock_test_wakes(void) UB_BD_LOCAL;
int ub_hook_open(const char *path);
int ub_hook_draw(uint32_t time);
int ub_hook_close(void);
int ub_hook_session_end(int notify);
int ub_hook_set_attr(const int32_t *attrs);
int ub_hook_set_display(uint32_t mode);

static volatile uint32_t fw_clock = 7;
static volatile unsigned char fw_loaded = 1;

int main(void) {
 struct ub_api api = {&fw_clock, &fw_loaded, 0};
 struct ub_sub_state st;
 struct ub_clock_snap c, p;
 int32_t rec[5];
 uint32_t mask, g;
 ub_test_bind(&api);
 ub_test_reset();

 /* S1: TEXT's post bound at initialize(), tests included: it reaches the controller's eventfd */
 g = ub_ctl_test_posts();
 ub_engines_test_post();
 CHECK(ub_ctl_test_posts() == g + 1u);

 /* S3: the natural Open: no engine for the file, 3, the loaded byte as stock has it at an Open (0, F4); a new
  * playback generation, ACTIVE without a subtitle */
 g = ub_life_play_gen();
 fw_loaded = 0;
 CHECK(ub_hook_open("/mnt/usb/sub/a.srt") == 3);
 CHECK(fw_loaded == 0 && ub_life_play_gen() == g + 1 && ub_life_live());
 g = ub_life_play_gen();

 /* S2: the clock readers: nothing published yet for g; after the clock thread's step, the current playback's
  * copy for the engines and for the presenter's binding of g; another generation is never returned */
 memset(&c, 0, sizeof c); memset(&p, 0, sizeof p);
 CHECK(ub_clock_read(&c) == -1);
 ub_test_clock_pump();
 CHECK(ub_clock_read(&c) == 0 && c.play_gen == g);
 CHECK(ub_clock_read_gen(&p, g) == 0 && p.play_gen == g);
 CHECK(ub_clock_read_gen(&p, g - 1) == -1 && p.play_gen == 0);
 CHECK(ub_hook_open("/mnt/usb/sub/b.srt") == 3 && ub_life_play_gen() == g + 1);
 CHECK(ub_clock_read(&c) == -1);                      /* the engines' read follows the new playback */
 memset(&p, 0, sizeof p);
 CHECK(ub_clock_read_gen(&p, g) == 0 && p.play_gen == g);   /* the presenter's binding still reads its own */
 ub_test_clock_pump();
 CHECK(ub_clock_read(&c) == 0 && c.play_gen == g + 1);

 /* S4: Draw without an engine: 3; its whole second reaches the clock's mailbox with this playback, and the clock
  * thread is woken */
 {uint32_t box[3], w0 = ub_clock_test_wakes();
  CHECK(ub_hook_draw(12) == 3);
  CHECK(!ub_clock_test_draw(box) && box[0] == ub_life_play_gen() && box[1] == 12);
  CHECK(ub_clock_test_wakes() != w0);}
 ub_test_clock_pump();

 /* S5: Set_Attr's Position record into the kept settings; Set_DisplayMode without an engine: 3 */
 {int32_t pos[5] = {UB_ATTR_POSITION, 0, -7, 0, 0}; CHECK(ub_hook_set_attr(pos) == 3);}
 ub_ctl_test_settings(rec, &mask);
 CHECK(rec[2] == -7);
 CHECK(ub_hook_set_display(0) == 3);

 /* S6: a request through the controller (an invalid one: refused with its message) */
 {struct ub_sub_req r; memset(&r, 0, sizeof r);
  ub_test_refresh(&st); r.seq = 1; r.op = 99; r.epoch = st.epoch;
  ub_test_process(&r, &st);
  CHECK(st.result == UB_BAD_PATH && ub_receipt_find(&st, 1) && ub_receipt_find(&st, 1)->outcome == UB_BUS_O_REFUSED);}

 /* the end of the session: SessionEnd (the nested Close does not come without the loaded byte) */
 CHECK(ub_hook_session_end(0) == 0 && !ub_life_live());
 ub_test_refresh(&st);
 printf("bdplay_seams_test passed: 6 cases; TEXT's post bound at initialize, the two clock readers across "
        "a generation change, Open through the life record and the controller (3), Draw, Set_Attr and "
        "Set_DisplayMode through hooks.c, a request; every unit its own translation unit\n");
 return 0;
}
