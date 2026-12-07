/* TEXT mode through the real controller (backend.c + text_mode.h) with the
 * real libubsubtext (statically linked, FreeType 2.13.3 for Classic on the
 * host: the player's 2.3.11 is what fw2311 uses on the device) and fakes for
 * UFS, X11/Xdx, UCDD and the loader; the producer and presenter run inline on
 * a simulated clock (UB_TEXT_NO_THREAD).
 *
 *   shadow  retired: a handoff naming it is invalid, TEXT refuses to start it;
 *   own     the firmware's ESL is never opened (one engine);
 *           Set_DisplayMode turns TEXT on; cues appear on the fake 0x333
 *           buffer exactly as rendered, the window is mapped ahead, cleared at
 *           the end, released at Close;
 *   failure a session that fails for good is reopened once, the retry's own
 *           failure is the recovery state; typed failures (size, library);
 *           an unreadable file is no session (Open answers 3);
 *   cjk     the ROM's ZYXiHei mapped once, in place; ideographs drawn in Classic;
 *   status  the record the Configurator reads. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#define UB_PGS_NO_THREAD 1
#define UB_TEXT_NO_THREAD 1
static char play_path[160], lock_path[160], font_path[512], font_dir[100];
#define UB_PLAY_DAT play_path
#define UB_PLAY_LOCK lock_path
#define UB_TEXT_DIR "/tmp/ub820-text-test/ram"
#define UB_TEXT_FONT_DIR font_dir
#define UB_ST_BUNDLED_FONT_PREFIX "/tmp/ub820-text-test/font_"
/* the helper's files in the test's own directory (never the host's /tmp/ub820_*) */
#include "features/subtitles/helper/text_publish.h"   /* ub_br_private_write: the handoff as engage writes it */
#define UB_TEXT_ENC_CHOICE_FILE "/tmp/ub820-text-test/encoding.choice"
#include "tests/hosts/bdplay/bdplay_units.h"   /* with the one presenter's DAVEX runtime; present.c is linked */
#include "tests/hosts/bdplay/picker_world.h"
#include "tests/platform/log/log_demux.h"   /* the one RAM log's channels read back */
#include <dirent.h>
#include <assert.h>
#include <sys/file.h>
#include <errno.h>
#include <sys/stat.h>

#define CHECK(c) do { if (!(c)) { printf("subtitle_text_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static unsigned cases;

/* ------------------------------------------- the firmware's subtitle session */
static uint32_t clock_value = 1;
static unsigned char loaded_value;
static int text_on(void) { return eng_now() == &ub_engine_text; }
static int pgs_on(void) { return eng_now() == &ub_engine_pgs; }
/* TEXT's current session fails for good with a window error (as its presenter reports it) */
static void text_fail_window(void) {
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_ctl.failed_gen = ub_text_ctl.gen; ub_text_ctl.fail_code = UB_TEXT_FAIL_WINDOW; ub_text_ctl.state = UB_TEXT_STATE_FAILED;
 snprintf(ub_text_ctl.reason, sizeof ub_text_ctl.reason, "window or buffer could not be opened");
 pthread_mutex_unlock(&ub_text_ctl.lock);
}
/* Two-thread tests: the switch thread at SWITCH_SEAM inside a switch, the settings
 * lock held. */
struct gate2 { pthread_mutex_t m; pthread_cond_t c; int at, go; };
static struct gate2 g_switch = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0};
static void gate2_arrive(struct gate2 *g) { pthread_mutex_lock(&g->m); g->at = 1; pthread_cond_broadcast(&g->c); while (!g->go) pthread_cond_wait(&g->c, &g->m); pthread_mutex_unlock(&g->m); }
static void gate2_wait_at(struct gate2 *g) {   /* fails the test after 5 s instead of hanging */
 struct timespec dl;
 int rc = 0;
 clock_gettime(CLOCK_REALTIME, &dl); dl.tv_sec += 5;
 pthread_mutex_lock(&g->m);
 while (!g->at && rc != ETIMEDOUT) rc = pthread_cond_timedwait(&g->c, &g->m, &dl);
 pthread_mutex_unlock(&g->m);
 CHECK(g->at);
}
static void gate2_release(struct gate2 *g) { pthread_mutex_lock(&g->m); g->go = 1; pthread_cond_broadcast(&g->c); pthread_mutex_unlock(&g->m); }
static void gate2_reset(struct gate2 *g) { g->at = g->go = 0; }
static void switch_seam(int where) { (void)where; gate2_arrive(&g_switch); }

/* --------------------------------------------------------------- UFS */
static const char srt[] =
 "1\r\n00:00:01,000 --> 00:00:02,500\r\nHello world\r\n\r\n"
 "2\r\n00:00:02,500 --> 00:00:04,000\r\nDruga linia\r\nz\xc5\xbc\xc3\xb3\xc5\x82" "ci\xc4\x85 i \xc4\x87ma\r\n\r\n"
 "3\r\n00:00:05,000 --> 00:00:06,000\r\n<i>Third</i> cue\r\n\r\n"
 "4\r\n00:00:07,000 --> 00:00:07,060\r\nShort\r\n\r\n";
struct fake_file { const char *path; const uint8_t *data; size_t n; };
static struct fake_file files[40];
static unsigned nfiles;
static struct { int used; unsigned file; uint64_t pos; } handles[16];
static unsigned open_handles;
static int f_init(void) { return 0; }
static int f_open(const char *path, uint32_t flags, uint32_t mode, uint32_t *h) {
 unsigned i, k;
 (void)flags; (void)mode;
 for (i = 0; i < nfiles; i++)
  if (!strcmp(files[i].path, path)) {
   for (k = 1; k < 16; k++) if (!handles[k].used) { handles[k].used = 1; handles[k].file = i; handles[k].pos = 0; *h = k; open_handles++; return 0; }
   return -10;
  }
 return -2;
}
static void (*read_hook)(void);   /* runs once at the next read (a re-read in progress) */
static int f_read(uint32_t h, void *buf, uint64_t n, uint64_t *got) {
 const struct fake_file *f;
 uint64_t k;
 if (read_hook) { void (*hk)(void) = read_hook; read_hook = 0; hk(); }
 CHECK(h < 16 && handles[h].used);
 f = &files[handles[h].file];
 k = handles[h].pos >= f->n ? 0 : f->n - handles[h].pos;
 if (k > n) k = n;
 if (k > 1000) k = 1000;              /* short reads, as UFS gives them */
 memcpy(buf, f->data + handles[h].pos, (size_t)k);
 handles[h].pos += k; *got = k;
 return 0;
}
static int f_close(uint32_t h) { CHECK(h < 16 && handles[h].used); handles[h].used = 0; open_handles--; return 0; }
int UFS_OpenDir(const char *path, uint32_t *h) { (void)path; *h = 1; return 0; }
int UFS_ReadDir(uint32_t h, void *p, void **res) { (void)h; (void)p; *res = 0; return 0; }
int UFS_CloseDir(uint32_t h) { (void)h; return 0; }

/* --------------------------------------------------- X11 / Xdx / UCDD */
#define FAKE_ADDRESS 0x90000000u
static uint8_t *screen;
static int x_open_calls, x_close_calls, mapped, map_calls, ucdd_maps, ucdd_unmaps;
static unsigned updates, syncs;
static char dpy_token;
static uint64_t sim_ms;
static uint64_t sim_now(void) { return sim_ms; }
static void sim_sleep(unsigned ms) { sim_ms += ms; }
static int x_open_fail;   /* the next x_open calls that fail */
static void *x_open(const char *name) { CHECK(!strcmp(name, ":0.9")); x_open_calls++; if (x_open_fail) { x_open_fail--; return 0; } return &dpy_token; }
static unsigned long x_root(void *d) { CHECK(d == &dpy_token); return 0x10; }
static unsigned long x_create(void *d, unsigned long root, int x, int y, unsigned w, unsigned h, unsigned bw, unsigned long b, unsigned long bg) {
 (void)d; (void)root; (void)x; (void)y; (void)bw; (void)b; (void)bg; CHECK(w == 1920 && h == 1080); return 0x20;
}
static int x_layer(void *d, unsigned long w, int l) { (void)d; (void)w; CHECK(l == 0); return 0; }
static int x_buffer(void *d, unsigned long w, int i, uint32_t a, int pitch, int ww, int hh) { (void)d; (void)w; (void)i; CHECK(a == FAKE_ADDRESS && pitch == 7680 && ww == 1920 && hh == 1080); return 0; }
/* D changed from another thread while an update is out (inside the send window) */
static void (*x_update_hook)(void);
static int x_update(void *d, unsigned long w, void *r, int i) {
 const struct { int16_t x, y; uint16_t w, h; } *rr = r;
 (void)d; (void)w; (void)i;
 CHECK(rr->x >= 0 && rr->y >= 0 && rr->x + rr->w <= 1920 && rr->y + rr->h <= 1080);
 updates++;
 if (x_update_hook) x_update_hook();
 return 0;
}
static int x_map(void *d, unsigned long w) { (void)d; (void)w; mapped = 1; map_calls++; return 0; }
static unsigned unmap_calls;
static int x_unmap(void *d, unsigned long w) { (void)d; (void)w; mapped = 0; unmap_calls++; return 0; }
static int x_destroy(void *d, unsigned long w) { (void)d; (void)w; return 0; }
static int x_sync(void *d, int discard) { (void)d; (void)discard; syncs++; sim_ms += 20; return 0; }   /* the server's round trip */
static int x_close(void *d) { (void)d; x_close_calls++; return 0; }
static void *x_handler(void *h) { (void)h; return 0; }
static int ucdd_map(uint32_t id) { CHECK(id == 0x333); ucdd_maps++; return 0; }
static int ucdd_info(uint32_t id, void *p) { uint32_t *info = p; CHECK(id == 0x333); info[1] = 1; info[2] = FAKE_ADDRESS; info[3] = FAKE_ADDRESS; info[4] = 1920 * 1080 * 4; return 0; }
static int ucdd_unmap(uint32_t id) { CHECK(id == 0x333); ucdd_unmaps++; return 0; }
static uint8_t *buffer(uint32_t a) { return a == FAKE_ADDRESS ? screen : 0; }
static int x_flush(void *d) { (void)d; return 0; }
static const struct ub_pgs_platform fake_pf = {f_init, f_open, f_read, 0, f_close, 0, ub_obs_read, ub_clock_read, ub_hrt_next_vsync};
/* the window's calls, as the presenter's DAVEX runtime makes them */
static const struct ub_dvx_x fake_x = {x_open, x_root, x_create, x_layer, x_buffer, x_update, x_map, x_unmap, x_destroy, x_sync,
 x_close, x_handler, ucdd_map, ucdd_info, ucdd_unmap, buffer, x_flush};

/* --------------------------------------------------------------- loader */
static char lib_path[UB_TEXT_PATH_BYTES - 8];
static int dl_opens;
static void *dl_open(const char *p) {
 char real[256];
 ssize_t n;
 dl_opens++;
 CHECK(!strncmp(p, "/proc/self/fd/", 14));          /* the descriptor that was hashed, not the name again */
 n = readlink(p, real, sizeof real - 1);
 if (n <= 0) return 0;
 real[n] = 0;
 return !strcmp(real, lib_path) ? (void *)&dl_opens : 0;
}
/* the encoding class TEXT's control holds for the file (UB_ST_ENC_*, 0: none) and its BOM */
static uint32_t text_encoding(uint32_t *bom) {
 uint32_t enc;
 pthread_mutex_lock(&ub_text_ctl.lock);
 enc = ub_text_ctl.encoding; *bom = ub_text_ctl.bom;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return enc;
}
static void *dl_sym(void *h, const char *n) {
 if (h == (void *)&dl_opens && !strcmp(n, "ub_subtext_get_api")) return (void *)ub_subtext_get_api;
 return 0;                            /* RTLD_DEFAULT: no player FreeType on the host, Classic on ft213 */
}
static const char *dl_error(void) { return "fake"; }
/* the platform's live() as the controller binds it: the playback the choice was admitted in is
 * OPENING or ACTIVE now. TEXT's own cases that start it with no playback (ub_text_start_ms after a Close) name the
 * pseudo playback TPF_ALONE, live while the life record has none */
#define TPF_ALONE 0xA10Eu
static int tpf_live(uint32_t gen) { return gen == TPF_ALONE ? !ub_life_live_gen() : gen && ub_life_live_gen() == gen; }
static uint32_t play_gen(void) { uint32_t g = ub_life_live_gen(); return g ? g : TPF_ALONE; }
static const struct ub_text_platform fake_tpf = {dl_open, dl_sym, dl_error, tpf_live};

/* ------------------------------------------------------------- fixture */
static void write_file(const char *path, const void *data, size_t n, mode_t mode) {
 int fd;
 unlink(path);
 fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
 CHECK(fd >= 0 && write(fd, data, n) == (ssize_t)n && !close(fd));
 chmod(path, mode);
}
/* Files in TEXT's directory other than the bootstrap pair (the handoff and the library;
 * here the fixture's names exactly, handoff() below): none may appear. remove: delete them
 * (an earlier run's records). */
static unsigned text_dir_others(int remove) {
 DIR *d = opendir(UB_TEXT_DIR);
 struct dirent *e;
 unsigned n = 0;
 CHECK(d);
 while ((e = readdir(d))) {
  char path[sizeof UB_TEXT_DIR + 1 + sizeof e->d_name];
  if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !strcmp(e->d_name, "handoff") ||
      !strcmp(e->d_name, UB_TEXT_LIB_PREFIX "test.so")) continue;
  n++;
  if (remove) { CHECK(snprintf(path, sizeof path, "%s/%s", UB_TEXT_DIR, e->d_name) < (int)sizeof path); unlink(path); }
  else printf("subtitle_text_test: %s/%s is not the bootstrap pair\n", UB_TEXT_DIR, e->d_name);
 }
 closedir(d);
 return n;
}
static void handoff(int mode, int good_sha) {
 static const char lib[] = "a stand-in for libubsubtext: the loader is faked, its check is real";
 struct ub_text_handoff h;
 struct ub_sha256 s;
 mkdir("/tmp/ub820-text-test", 0700); mkdir(UB_TEXT_DIR, 0700);
 snprintf(lib_path, sizeof lib_path, "%s/libubsubtext-test.so", UB_TEXT_DIR);
 write_file(lib_path, lib, sizeof lib, 0500);
 memset(&h, 0, sizeof h);
 h.magic = UB_TEXT_HANDOFF_MAGIC; h.version = UB_TEXT_HANDOFF_VERSION; h.size = sizeof h; h.mode = (uint32_t)mode;
 snprintf(h.library, sizeof h.library, "%s", lib_path);
 ub_sha256_init(&s); ub_sha256_feed(&s, lib, sizeof lib); ub_sha256_end(&s, h.sha256);
 if (!good_sha) h.sha256[0] = h.sha256[0] == '0' ? '1' : '0';
 h.library_bytes = sizeof lib; h.font_percent = 122; h.bottom_align = 1;
 if (mode == UB_TEXT_NATIVE) { unlink(UB_TEXT_HANDOFF); return; }
 CHECK(!ub_br_private_write(UB_TEXT_HANDOFF, &h, sizeof h));
}
static void playdat(signed char position, unsigned char size, unsigned char on) {
 unsigned char rec[8] = {(unsigned char)position, 0, size, 0, 0, on, 0, 0};
 write_file(play_path, rec, sizeof rec, 0600);
}
static void bind_api(void) {
 struct ub_api a;
 memset(&a, 0, sizeof a);
 a.clock = &clock_value; a.loaded = &loaded_value;
 ub_test_bind(&a);
}
/* The player's OPTIONS change as stock apl_meda_bdplay makes it (0x185e0): the
 * Set_Attr record (hooked), then play_dat's byte for that field (b0 position, b2 size,
 * b3 sync, b4 code). */
static void player_change(const int32_t *rec) {
 unsigned char b[8];
 FILE *f = fopen(play_path, "r+b");
 CHECK(ub_hook_set_attr(rec) == 0 || rec[0] == 0);
 CHECK(f && fread(b, 1, 8, f) == 8);
 if (rec[0] == 1) b[4] = (unsigned char)rec[1];
 if (rec[0] == 2) b[0] = (unsigned char)(signed char)-rec[2];
 if (rec[0] == 3) b[2] = (unsigned char)rec[3];
 if (rec[0] == 4) b[3] = (unsigned char)(signed char)rec[4];
 CHECK(!fseek(f, 0, SEEK_SET) && fwrite(b, 1, 8, f) == 8 && !fclose(f));
}
static void reset_all(void) {
 ub_test_reset();
 loaded_value = 0;
 memset(screen, 0, 1920u * 1080u * 4u);
 x_open_calls = x_close_calls = mapped = map_calls = ucdd_maps = ucdd_unmaps = 0; updates = syncs = 0;
 { struct ub_text_style none; memset(&none, 0, sizeof none); ub_text_style(&none); }   /* no saved look: Classic */
 ub_text_room_take(0);   /* no room open */
}
/* engage's STYLE snapshot through the controller: its pair handed to TEXT (controller.c style_hand; the read of
 * engage's blob is text_style_pair_test's), then Classic's height as the env tick applies it (style_position) */
static uint32_t style_next = 1;
static void style_take(const char *look, int fp, int pos) {
 struct ub_style_topic t;
 memset(&t, 0, sizeof t);
 t.epoch = 0x5eed; t.generation = style_next++; t.font_percent = (int16_t)fp; t.position = (int16_t)pos;
 ub_test_ctl_lock(); style_hand(&t, look, look ? (uint32_t)strlen(look) : 0); style_position(); ub_test_ctl_unlock();
}

/* ------------------------------------------- the one presenter */
/* The one presenter (present.c, linked) on backend.c's DAVEX runtime over the fake X11/Xdx/UCDD
 * (ub_test_presenter; set up again at every reset), driving TEXT's source operations (text_source.h) and,
 * after a switch, PGS's; stepped inline by the test, and by the Close and SessionEnd hooks while they wait
 * for the END. backend.c is its controller: it binds the running engine's session with a new bind_id,
 * mirrors the display intent and ends the playback at Close and SessionEnd. */
#define TS(f) (ub_text_src.f)                  /* TEXT's presenter-side state */
#define WIN_UP() (pres_drt.w.dpy != 0)
static struct ub_pres_health ops_health(void) { struct ub_pres_health h; ub_pres_health(&h); return h; }
static void ops_begin(void) { ub_test_presenter(&fake_x); }
/* one step of the presenter (the PGS decode thread first, for a PGS binding) */
static void present_step(void) { (void)ub_pgs_produce(); (void)ub_pres_step(); }
/* the playback ended now, as SessionEnd ends it, and its END waited for (cleared, unmapped, released) */
static void ops_settle(void) { (void)ub_pres_wait(ub_pres_end(ub_life_play_gen()), UB_PRES_END_WAIT_MS); }
static int hook_close(void) { return ub_hook_close(); }

/* ------------------------------------------------- the simulated playback */
/* the clock thread's steps, inline: a lane sample (precise unless paused) or a whole-second Draw time into
 * the one estimator (media_clock.h), published and told to the engine */
static void clock_in(uint64_t ticks, uint64_t stamp, int precise) {
 clock_sync(ub_pgs_ms()); clock_apply(ticks, stamp, precise, 0, ub_pgs_ms());
}
static void clock_coarse_in(uint64_t ticks, uint64_t stamp) {
 clock_sync(ub_pgs_ms()); clock_apply(ticks, stamp, 0, 1, ub_pgs_ms());
}
static int64_t media_ms = -1;      /* -1: no clock yet */
static int64_t stall_coarse_at;     /* the media time the stalled Draw clock repeats */
static int media_paused;
static uint64_t last_sample, stall_until, stall_coarse;   /* stall_coarse: a coarse Draw sample every 16 ms while stalled */
/* Runs both TEXT roles inline, 1 ms at a time, with a precise sample every
 * 20 ms (media time advancing with the clock unless paused). */
static void run(uint64_t ms) {
 uint64_t end = sim_ms + ms;
 while (sim_ms < end) {
  uint64_t before = sim_ms;
  if (media_ms >= 0 && sim_ms - last_sample >= 20 && sim_ms >= stall_until) { clock_in((uint64_t)media_ms * 45u, sim_ms, !media_paused); last_sample = sim_ms; }
  else if (media_ms >= 0 && sim_ms < stall_until && stall_coarse && sim_ms - stall_coarse >= 16) { clock_coarse_in((uint64_t)(stall_coarse_at) * 45u, sim_ms); stall_coarse = sim_ms; }
  (void)ub_text_produce();
  present_step();
  if (sim_ms == before) sim_ms++;
  if (media_ms >= 0 && !media_paused) media_ms += (int64_t)(sim_ms - before);
 }
}
static void seek_to(int64_t ms) { media_ms = ms; clock_in((uint64_t)media_ms * 45u, sim_ms, !media_paused); last_sample = sim_ms; }

/* The engine as an independent reference: the same font, attributes and
 * cue time, rendered to a canvas with CLEAR. */
static const struct ub_subtext_api *R;
static struct ub_st_engine *re;
static struct ub_st_subs *rsubs;
static uint8_t *ref;
static void reference_init(void) {
 struct ub_st_host host = {sizeof host, 0, 0, 0, 0};
 struct ub_st_limits lim = {sizeof lim, 24u << 20, 0, 0, 0, 0, 0};
 struct ub_st_parse_opts po = {sizeof po, 0, 1, 0};
#define FONT(family, file, name) {family, file},
 static const struct { const char *family, *file; } rom[UB_ST_ROM_FONTS] = { UB_ST_ROM_FONT_LIST(FONT) };
#undef FONT
 uint32_t id, ids[UB_ST_ROM_FONTS], i, nids = 0;
 R = ub_subtext_get_api(UB_SUBTEXT_ABI);
 CHECK(R && !R->engine_create(&host, &lim, &re));
 for (i = 0; i <= UB_ST_ROM_FONTS; i++) {   /* as the payload: F015T for Classic, then every ROM font on ft213 */
  struct ub_st_font_opts fo = {sizeof fo, i ? UB_ST_BACKEND_FT213 : UB_ST_BACKEND_AUTO_CLASSIC, 0, 0, rom[i ? i - 1 : 0].family};
  char p[600];
  snprintf(p, sizeof p, "%s%s", font_dir, strrchr(rom[i ? i - 1 : 0].file, '/'));
  CHECK(!R->font_add_path(re, p, &fo, &id));
  if (i) ids[nids++] = id;
 }
 CHECK(!R->font_set_fallbacks(re, ids, 1));
 CHECK(!R->subs_parse(re, srt, sizeof srt - 1, &po, &rsubs, 0));
 ref = malloc(1920u * 1080u * 4u);
 CHECK(ref);
}
/* the look the reference resolves (0: Classic) and a text.brightness override for [style] (-1 none) */
static const char *ref_look;
static int ref_bright = -1;
static struct ub_st_style *ref_style(int size_step, int level) {
 struct ub_st_native_attrs na = {sizeof na, size_step, -8, 122, 1, level, 0};
 struct ub_st_style_doc *d = 0;
 struct ub_st_style *st = 0;
 if (ref_look || ref_bright >= 0) CHECK(!R->style_doc_parse(re, ref_look ? ref_look : "", ref_look ? (uint32_t)strlen(ref_look) : 0, &d, 0));
 if (ref_bright >= 0) { char v[12]; snprintf(v, sizeof v, "%d%%", ref_bright); CHECK(!R->style_set(d, UB_ST_SCOPE_BASE, "text.brightness", v)); }
 CHECK(!R->style_resolve(re, d, UB_ST_PROFILE_SDR, &na, &st));
 if (d) R->style_doc_free(d);
 return st;
}
/* the reference picture at subtitle time t (90 kHz) with size step and level */
static void reference(int64_t t, int size_step, int level) {
 struct ub_st_style *st = ref_style(size_step, level);
 struct ub_st_frame_key key = {sizeof key, 0, {0}, 0};
 struct ub_st_layout *l = 0;
 struct ub_st_surface s = {sizeof s, ref, 7680, 1920, 1080, UB_ST_FORMAT_ARGB32};
 struct ub_st_render_opts o = {sizeof o, 0, 0, UB_ST_RENDER_CLEAR};
 struct ub_st_rect rg[4];
 uint32_t n;
 memset(ref, 0, 1920u * 1080u * 4u);
 CHECK(!R->subs_at(rsubs, t, &key, 0));
 if (key.n) { CHECK(!R->frame_layout(re, st, rsubs, &key, &l)); CHECK(!R->frame_render(re, l, &s, &o, rg, 4, &n)); R->layout_free(l); }
 R->style_free(st);
}
static unsigned nonzero(const uint8_t *p) { size_t i; unsigned k = 0; for (i = 0; i < 1920u * 1080u * 4u; i += 4) k += *(const uint32_t *)(const void *)(p + i) != 0; return k; }

/* B0: the player's partial Set_Attr records, as built at
 * its three call sites, change only their own field in TEXT; the other
 * fields, the sync with them, stay. A code record re-parses (new epoch) without a restyle,
 * size and position restyle without a new epoch, sync is a new epoch. Ends where it began.
 * Helper's model: TEXT's sync is D (its seconds); the player's
 * Synchronization record (selector 4) sets D where no window exists; a whole record's
 * sync does not. */
static void partial_records(void) {
 int32_t keep[5], code[5] = {1, 1, 0, 0, 0}, size[5] = {3, 0, 0, 0, 0}, pos[5] = {2, 0, 0, 0, 0}, sync[5] = {4, 0, 0, 0, 0}, bad[5] = {9, 1, 2, 3, 4};
 uint32_t ep, sg;
 int32_t orig[5], start[5];
 /* from a record where every field is set (code 1, a sync), so that a zero taken from a
  * partial record shows */
 run(20);
 memcpy(orig, ub_text_ctl.attrs, sizeof orig);
 memcpy(start, orig, sizeof start); start[1] = 1; start[4] = 3;
 CHECK(ub_hook_set_attr(start) == 0); run(40);
 CHECK(ub_text_ctl.attrs[4] == 0 && ub_text_ctl.sync_ms == sync_now());   /* a whole record's sync is not D */
 { int32_t s3[5] = {4, 0, 0, 0, 3}; CHECK(ub_hook_set_attr(s3) == 0); } run(40);
 memcpy(keep, ub_text_ctl.attrs, sizeof keep);
 CHECK(keep[0] == 0 && keep[1] == 1 && keep[4] == 0 && ub_text_ctl.sync_ms == 3000 && keep[2] == orig[2] && keep[3] == orig[3] && sync_now() == 3000);
 /* Character Code (0x18656, selector 1) */
 ep = ub_text_ctl.epoch; sg = ub_text_ctl.style_gen; code[1] = !keep[1];
 CHECK(ub_hook_set_attr(code) == 0); run(20);
 CHECK(ub_text_ctl.attrs[1] == code[1] && ub_text_ctl.attrs[2] == keep[2] && ub_text_ctl.attrs[3] == keep[3] && ub_text_ctl.attrs[4] == keep[4]);
 CHECK(ub_text_ctl.sync_ms == sync_now() && ub_text_ctl.epoch != ep && ub_text_ctl.style_gen == sg);
 code[1] = keep[1]; CHECK(ub_hook_set_attr(code) == 0); run(20);
 /* Size (0x18656, selector 3) */
 ep = ub_text_ctl.epoch; sg = ub_text_ctl.style_gen; size[3] = keep[3] == 1 ? 0 : 1;
 CHECK(ub_hook_set_attr(size) == 0); run(20);
 CHECK(ub_text_ctl.attrs[3] == size[3] && ub_text_ctl.attrs[1] == keep[1] && ub_text_ctl.attrs[2] == keep[2] && ub_text_ctl.attrs[4] == keep[4]);
 CHECK(ub_text_ctl.sync_ms == sync_now() && ub_text_ctl.epoch == ep && ub_text_ctl.style_gen != sg);
 size[3] = keep[3]; CHECK(ub_hook_set_attr(size) == 0); run(20);
 /* Position (0x18922, selector 2: -position) */
 ep = ub_text_ctl.epoch; sg = ub_text_ctl.style_gen; pos[2] = keep[2] - 3;
 CHECK(ub_hook_set_attr(pos) == 0); run(20);
 CHECK(ub_text_ctl.attrs[2] == pos[2] && ub_text_ctl.attrs[1] == keep[1] && ub_text_ctl.attrs[3] == keep[3] && ub_text_ctl.attrs[4] == keep[4]);
 CHECK(ub_text_ctl.sync_ms == sync_now() && ub_text_ctl.epoch == ep && ub_text_ctl.style_gen != sg);
 pos[2] = keep[2]; CHECK(ub_hook_set_attr(pos) == 0); run(20);
 /* Synchronization (0x18656, selector 4): only the sync */
 ep = ub_text_ctl.epoch; sync[4] = keep[4] + 2;
 CHECK(ub_hook_set_attr(sync) == 0); run(20);
 CHECK(ub_text_ctl.attrs[4] == 0 && ub_text_ctl.sync_ms == sync[4] * 1000 && ub_text_ctl.attrs[1] == keep[1] && ub_text_ctl.attrs[2] == keep[2] && ub_text_ctl.attrs[3] == keep[3]);
 CHECK(ub_text_ctl.epoch != ep && sync_now() == sync[4] * 1000);
 sync[4] = keep[4]; CHECK(ub_hook_set_attr(sync) == 0); run(20);
 /* not a record the player sends: nothing */
 CHECK(ub_hook_set_attr(bad) == 0); run(20);
 CHECK(!memcmp(ub_text_ctl.attrs, keep, sizeof keep));
 { int32_t s0[5] = {4, 0, 0, 0, 0}; CHECK(ub_hook_set_attr(s0) == 0); }
 CHECK(ub_hook_set_attr(orig) == 0); run(60);                              /* back to the test's record */
 CHECK(!memcmp(ub_text_ctl.attrs, orig, sizeof orig));
}
/* Shadow and native are retired (one engine): TEXT refuses to start
 * shadow, and a handoff naming either mode is not valid (the session fails as
 * LIBRARY, the handoff's code); only own is. */
static void shadow_retired_test(void) {
 struct ub_engine_now en;
 static const unsigned modes[2] = {UB_TEXT_SHADOW, UB_TEXT_NATIVE};
 struct ub_text_handoff h;
 unsigned k;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_text_start_ms("/mnt/usb/sub/sub.srt", UB_TEXT_SHADOW, 255, 0, 0) == -1 && !ub_text_ctl.want);
 for (k = 0; k < 2; k++) {
  handoff(UB_TEXT_OWN, 1);
  CHECK(!ub_br_private_read(UB_TEXT_HANDOFF, &h, sizeof h)); h.mode = modes[k]; CHECK(!ub_br_private_write(UB_TEXT_HANDOFF, &h, sizeof h));
  CHECK(!ub_text_handoff_ok(&h));
  CHECK(!ub_text_start_ms("/mnt/usb/sub/sub.srt", UB_TEXT_OWN, 255, 0, 0));
  media_ms = 0; run(50);
  ub_text_engine_now(&en);
  CHECK(en.failed && en.fail_code == UB_ENGINE_FAIL_LIBRARY && !en.ready);
  ub_text_stop("test"); run(10);
 }
 handoff(UB_TEXT_OWN, 1);
 CHECK(!ub_br_private_read(UB_TEXT_HANDOFF, &h, sizeof h) && ub_text_handoff_ok(&h));
 media_ms = -1;
 cases++;
}
/* D in ms (sub_sync.h; PROPOSAL 4.2): TEXT own shows at media time m the picture of
 * subtitle time m + D, for a negative fractional D, -5 min and +5 min (clamped); each
 * change of D is a new epoch; once D has an owner the record's seconds are not D. */
static int text_log_has(const char *what);
static void text_scan_changes_d(void) { ub_text_set_sync_ms(20); }
static pthread_t race_tid;
static volatile int race_done, race_seen, race_started;
static void *race_setter(void *u) { (void)u; ub_text_set_sync_ms(-2000); __atomic_store_n(&race_done, 1, __ATOMIC_RELEASE); return 0; }
static void text_update_races_d(void) {
 int i;
 if (race_started++) return;
 CHECK(!pthread_create(&race_tid, 0, race_setter, 0));
 for (i = 0; i < 100 && !__atomic_load_n(&race_done, __ATOMIC_ACQUIRE); i++) usleep(1000);
 race_seen = __atomic_load_n(&race_done, __ATOMIC_ACQUIRE);
}
static void sync_ms_test(void) {
 uint32_t e0, bom = 9;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 /* a saved look the library refuses: TEXT shows Classic, it does not fail (PROPOSAL 2.2) */
 {
  static const char bad[] = "[style]\ntext.color = \xc3\x28\n";
  style_take(bad, 122, -8);
 }
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; run(100);
 CHECK(ub_text_ctl.state == UB_TEXT_STATE_READY && ub_text_ctl.fail_code == UB_TEXT_FAIL_NONE);
 CHECK(text_log_has("the look: line") && text_log_has("); Classic"));
 style_take(0, 122, -8);
 /* the file's encoding class as TEXT read it (its control's) */
 CHECK(text_encoding(&bom) == UB_ST_ENC_UTF8 && bom == 0);
 e0 = ub_text_ctl.epoch;
 {   /* the Helper core's view (sub_sync.h): session and D in one snapshot */
  struct ub_engine_now en;
  uint32_t g0;
  ub_text_engine_now(&en);
  CHECK(en.active && en.line_ready && en.owned && en.session == ub_text_ctl.gen);   /* the core starts TEXT in ms: D is owned */
  g0 = en.sync_gen;
  ub_text_set_sync_ms(-1250);                                 /* subtitles 1.25 s later */
  ub_text_engine_now(&en);
  CHECK(en.owned && en.sync_ms == -1250 && en.sync_gen != g0);
 }
 CHECK(ub_text_ctl.sync_ms == -1250 && ub_text_ctl.epoch != e0);
 seek_to(3600); run(300);                                     /* media 3.9 s = subtitle 2.65 s: cue 2 */
 reference((int64_t)(media_ms - 1250) * 90, 0, 255);
 CHECK(nonzero(ref) > 1000 && !memcmp(screen, ref, 1920u * 1080u * 4u));
 seek_to(2400); run(100);                                     /* media 2.5 s = subtitle 1.25 s: cue 1 */
 reference((int64_t)(media_ms - 1250) * 90, 0, 255);
 CHECK(nonzero(ref) > 1000 && !memcmp(screen, ref, 1920u * 1080u * 4u));
 ub_text_set_sync_ms(-300000);                                /* -5 min */
 seek_to(301400); run(200);                                   /* subtitle 1.6 s: cue 1 */
 reference((int64_t)(media_ms - 300000) * 90, 0, 255);
 CHECK(nonzero(ref) > 1000 && !memcmp(screen, ref, 1920u * 1080u * 4u));
 seek_to(4000); run(200);                                     /* a subtitle time before 0: nothing */
 CHECK(nonzero(screen) == 0);
 /* line now on the producer (cues 1.0-2.5, 2.5-4.0, 5.0-6.0, 7.0-7.06 s), paused: K = 0 */
 {
  struct ub_line_ans a;
  ub_text_set_sync_ms(0);
  media_paused = 1; seek_to(3600); run(50);
  ub_text_line_ask(1, +1, 250, -1); run(20); CHECK(ub_text_line_answer(1, &a) && a.ok && a.d_ms == 1400 && a.base_ms == 0);   /* next: cue 3 */
  ub_text_line_ask(2, -1, 250, -1); run(20); CHECK(ub_text_line_answer(2, &a) && a.ok && a.d_ms == -1100 && a.start90 == 225000);                   /* last: cue 2 */
  ub_text_set_sync_ms(-1100); run(20);
  ub_text_line_ask(3, -1, 250, 225000); run(20); CHECK(ub_text_line_answer(3, &a) && a.ok && a.d_ms == -2600 && a.base_ms == -1100);   /* again: cue 1 */
  ub_text_line_ask(4, +1, 250, -1); run(20); CHECK(ub_text_line_answer(4, &a) && a.ok && a.d_ms == 1400);                    /* next after cue 2: cue 3 */
  ub_text_set_sync_ms(3500); run(20);
  ub_text_line_ask(5, +1, 250, -1); run(20); CHECK(ub_text_line_answer(5, &a) && !a.ok);                                    /* after cue 4 nothing */
  ub_text_set_sync_ms(3400); run(20);
  ub_text_line_ask(6, +1, 0, -1); run(20); CHECK(ub_text_line_answer(6, &a) && !a.ok);                                      /* s = 7.0 s, cue 4 starts there: none after */
  /* first RED 5 ms after a start: that cue */
  ub_text_set_sync_ms(0); seek_to(5005); run(20);
  ub_text_line_ask(7, -1, 0, -1); run(20); CHECK(ub_text_line_answer(7, &a) && a.ok && a.d_ms == 0);
  /* playing, K = 250 ms: the 60 ms cue 4 picked at the compensated time has gone at the actual
   * one: not offered */
  media_paused = 0; seek_to(7300); run(20);
  ub_text_line_ask(8, -1, 250, -1); CHECK(ub_text_line_answer(8, &a) == 0); run(5); CHECK(ub_text_line_answer(8, &a) && !a.ok);
  media_paused = 1;
  /* asked, then D changes before the producer serves it: the answer carries the old D generation */
  ub_text_line_ask(9, +1, 0, -1); ub_text_set_sync_ms(10); run(20);
  CHECK(ub_text_line_answer(9, &a) && !a.ok && a.sync_gen != ub_text_ctl.sync_gen);
  /* D changes between the scan and the publication: "none" */
  ub_line_scan_hook = text_scan_changes_d;
  ub_text_line_ask(10, +1, 0, -1); run(20); CHECK(ub_text_line_answer(10, &a) && !a.ok);
  ub_line_scan_hook = 0;
  /* a late parse of another session does not publish its encoding */
  {
   char why[64]; int code = 0; uint32_t g = ub_text_p.gen, bom2 = 7;
   pthread_mutex_lock(&ub_text_ctl.lock); ub_text_ctl.encoding = 0; pthread_mutex_unlock(&ub_text_ctl.lock);
   ub_text_p.gen = g - 1;
   CHECK(!ub_text_parse("/mnt/usb/sub/sub.srt", 0, 0, 0, why, sizeof why, &code));
   ub_text_p.gen = g;
   CHECK(text_encoding(&bom2) == 0);
  }
  media_paused = 0;
 }
 /* D changes inside the send window (after the authorisation, while its update is out): the setter does
  * not wait for the X server (no lock is held across X); the one authorised submission
  * completes and the next step plans for the new D */
 media_paused = 0; ub_text_set_sync_ms(0); seek_to(1100); run(300);
 {
  x_update_hook = text_update_races_d; race_started = 0; race_done = 0;
  seek_to(2600); run(300);                                    /* cue 2 goes out: the hook fires in its update */
  x_update_hook = 0;
  CHECK(race_started);
  pthread_join(race_tid, 0);
  CHECK(race_seen == 1 && ub_text_ctl.sync_ms == -2000);
  run(100); reference((int64_t)(media_ms - 2000) * 90, 0, 255);
  CHECK(!memcmp(screen, ref, 1920u * 1080u * 4u));           /* then what the new D shows at the media time of now */
 }
 ub_text_set_sync_ms(400000);                                 /* +5 min at most */
 CHECK(ub_text_ctl.sync_ms == 300000);
 /* a start in ms claims D: the record's seconds do not take it back */
 ub_text_ctl.sync_owned = 0;
 CHECK(!ub_text_start_ms("/mnt/usb/sub/sub.srt", UB_TEXT_OWN, 255, -1250, ub_text_ctl.attrs));
 { int32_t sz[5] = {3, 0, 0, 1, 0}; CHECK(ub_hook_set_attr(sz) == 0); CHECK(ub_text_ctl.sync_ms == -1250 && ub_text_ctl.sync_owned); }
 bd.sync_window = 1;   /* with the window the row is not D's (backend.c) */
 { int32_t a[5] = {4, 0, 0, 0, 2}; e0 = ub_text_ctl.epoch; CHECK(ub_hook_set_attr(a) == 0); CHECK(ub_text_ctl.sync_ms == -1250 && ub_text_ctl.epoch == e0); }
 bd.sync_window = 0;
 ub_text_set_sync_ms(0);
 CHECK(ub_hook_close() == 0);
 { uint32_t bom3 = 5; CHECK(text_encoding(&bom3) == 0 && bom3 == 0); }   /* stopped: no encoding class */
 ub_text_ctl.sync_owned = 0;   /* the other scenarios use the record's seconds */
 media_ms = -1;
 cases++;
}
static void own_test(void) {
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0);
 CHECK(text_on() && loaded_value == 1);
 CHECK(ub_hook_set_display(0) == 0 && own_display_on());   /* the firmware turns it on */
 media_ms = 0; media_paused = 0; run(1300);
 CHECK(x_open_calls == 1 && mapped && map_calls >= 1);          /* mapped ahead of cue 1 */
 reference(117000, 0, 255);
 CHECK(nonzero(ref) > 1000 && !memcmp(screen, ref, 1920u * 1080u * 4u));
 run(3000 - 1300);
 reference(270000, 0, 255);
 CHECK(!memcmp(screen, ref, 1920u * 1080u * 4u));
 run(4500 - 3000);
 CHECK(nonzero(screen) == 0 && updates > 0);
 CHECK(TS(c.commits) == 2 && TS(c.late) == 0 && TS(stale) == 0);
 CHECK(TS(due_max) <= UB_TEXT_LATE_MS);
 /* the menu's view: active, enabled */
 { struct ub_sub_state s; ub_test_refresh(&s); CHECK(s.active == 1 && s.enabled == 1); }
 { int32_t a[5] = {0, 0, 8, 1, 0}; CHECK(ub_hook_set_attr(a) == 0); }
 partial_records();
 /* Off and On through Set_DisplayMode */
 run(5200 - 4500);
 CHECK(nonzero(screen) > 0);
 /* a seek back into cue 2: a new epoch, shown again (exact pixels) */
 {
  uint32_t e0 = ub_text_ctl.epoch;
  seek_to(3000); run(100);
  CHECK(ub_text_ctl.epoch != e0);
  reference((int64_t)media_ms * 90, 1, 255);
  CHECK(nonzero(ref) > 1000 && !memcmp(screen, ref, 1920u * 1080u * 4u));
 }
 /* a level change (GREEN brightness through the native GC): Classic's fill grey */
 ub_text_set_level(128); run(50);
 reference((int64_t)media_ms * 90, 1, 128);
 CHECK(!memcmp(screen, ref, 1920u * 1080u * 4u));
 ub_text_set_level(255); run(50);
 /* the session's facts where they live (no status record): TEXT's control and the
  * counters it published; a summary is a log line and writes no file in TEXT's directory */
 {
  struct ub_engine_now en;
  ub_text_summary("test", 0);
  ub_text_engine_now(&en);
  CHECK(ub_text_ctl.mode == UB_TEXT_OWN && ub_text_ctl.state == UB_TEXT_STATE_READY && ub_text_ctl.cues == 4 && en.ready && en.cues == 4);
  CHECK(TS(c.commits) >= 3 && ub_text_ctl.stats.commits == TS(c.commits) && text_log_has("summary (test): "));
  CHECK(text_dir_others(0) == 0);
 }
 seek_to(5200); run(50);
 {
  unsigned before = updates;
  CHECK(ub_hook_set_display(1) == 0); run(30);
  CHECK(nonzero(screen) == 0 && updates > before);   /* the clear went out to the server, not only into the buffer */
 }
 CHECK(ub_hook_set_display(0) == 0); run(30);
 CHECK(nonzero(screen) > 0);
 /* Close: window down at once, buffer released; the loaded flag is stock's to clear after Close (F1) */
 CHECK(hook_close() == 0);
 CHECK(!text_on() && !WIN_UP() && x_close_calls == 1 && ucdd_unmaps == 1 && nonzero(screen) == 0 && loaded_value == 1);
 loaded_value = 0;
 run(10);
 media_ms = -1;
 cases++;
}
/* The payload loads the engine once per process; a test that wants the load
 * again (a failing library) first lets the producer free the session and
 * destroys the engine itself. */
static void unload_engine(void) {
 media_ms = -1;
 run(50);
 if (ub_text_lib.loaded && ub_text_lib.api) ub_text_lib.api->engine_destroy(ub_text_lib.e);
 ub_text_lib.e = 0; ub_text_lib.api = 0; ub_text_lib.loaded = 0; ub_text_lib.failures = 0;
}
/* Own mode at the edges. */
static void own_edges_test(void) {
 int32_t large[5] = {0, 0, 8, 2, 0};
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 ub_text_lib.failures = 0;
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0;
 /* a style change at the very moment cue 2 replaces cue 1: what shows is cue 2, Large */
 run(2500);
 CHECK(media_ms == 2500);
 CHECK(ub_hook_set_attr(large) == 0);
 run(100);
 reference((int64_t)media_ms * 90, 2, 255);
 CHECK(nonzero(ref) > 1000 && !memcmp(screen, ref, 1920u * 1080u * 4u));
 /* the 60 Hz shadow run: samples stalled for 200 ms while playing, just
  * after the clear of cue 2 went out ahead of its 4.0 s end. A stall is not a
  * pause: no replan, nothing discarded or dropped (before the fix this was a
  * replan whose old-epoch preparations counted as drops) */
 run((uint64_t)(3975 - media_ms));
 {
  uint32_t e0 = ub_text_ctl.epoch, dropped0 = ub_text_dropped_late, disc0 = TS(c.discarded);
  CHECK(TS(shown_for) == 4000 * 90);       /* committed ahead for the boundary */
  stall_until = sim_ms + 200; stall_coarse = sim_ms; stall_coarse_at = media_ms;   /* Draw keeps repeating the frozen time */
  run(150);                                       /* inside the stall: still played, the clear ahead kept */
  CHECK(nonzero(screen) == 0 && TS(shown_for) == 4000 * 90 && !ck.clk.explicit_pause && ck.clk.est.playing);   /* no Draw sample taken over the held precise one */
  run(250);
  stall_coarse = 0;
  CHECK(ub_text_ctl.epoch == e0 && ub_text_dropped_late == dropped0 && TS(c.discarded) == disc0 && TS(c.dropped) == 0);
  CHECK(nonzero(screen) == 0);
 }
 /* committed ahead for cue 3 (the commit leads its due time), then paused
  * before it: the screen goes back to what belongs to the paused moment */
 {
  int64_t until = 5000 - 12;
  run((uint64_t)(until - media_ms));
  media_paused = 1; clock_in((uint64_t)media_ms * 45u, sim_ms, 0); last_sample = sim_ms;
  run(200);
  reference((int64_t)media_ms * 90, 2, 255);
  CHECK(media_ms < 5000 && !memcmp(screen, ref, 1920u * 1080u * 4u));
 }
 /* paused inside a 60 ms cue: shown, and stays (no 80 ms margin while paused) */
 seek_to(7030);
 run(300);
 reference(7030 * 90, 2, 255);
 CHECK(nonzero(ref) > 100 && !memcmp(screen, ref, 1920u * 1080u * 4u));
 /* a second Open while TEXT shows (another playback): the old playback is quiesced (cleared,
  * unmapped, synced, the window released) before the new one binds; the new one starts hidden until the
  * firmware's switch */
 media_paused = 0;
 { uint32_t g = ub_text_ctl.gen; int c0 = x_close_calls; CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on() && ub_text_ctl.gen != g);
   run(50); CHECK(ub_text_src.session == ub_text_ctl.gen && !WIN_UP() && x_close_calls == c0 + 1 && nonzero(screen) == 0 && ops_health().bind_id == bd.pres_bound); }
 CHECK(ub_hook_set_display(0) == 0); seek_to(1100); run(300); CHECK(WIN_UP() && nonzero(screen) > 0);   /* cue 1 of the new playback */
 CHECK(hook_close() == 0);
 media_ms = -1;
 cases++;
}
/* The Subtitle Configurator's side: the saved look (the STYLE pair) and its
 * generation, ROOM_ENGINE's facts, the preview (plate, bars, subtitle, its record for ROOM_SHOWN,
 * lease end), GREEN's live edit. */
static uint32_t grey_over(uint32_t sp, uint32_t bg) {
 uint32_t a = sp >> 24, out = 0xff000000u, c;
 if (a == 255u) return sp;
 for (c = 0; c < 24; c += 8) { uint32_t v = ((sp >> c) & 255u) * a + ((bg >> c) & 255u) * (255u - a); out |= ((v + 127u) / 255u) << c; }
 return out;
}
static void write_text(const char *path, const char *text) { write_file(path, text, strlen(text), 0644); }
/* The room's request as the controller hands it once it admitted a ROOM_PREVIEW (controller.c room_mutation; the
 * wire and the admission are the e2e's): its number (never repeated), the room's bdplay.sock session and seq, the
 * facts (plates 0 film, 4 black, 5 grey, 6 white; frames 0 16:9, 2 2.39:1; samples 0 two, 1 one, 4 the film's cue),
 * the look; room_off is its end (ROOM_STOP, or the room's connection gone) */
static uint32_t room_req_next, c_room;
static void room_pv(uint32_t owner, uint32_t seq, int plate, int frame, int sample, int fp, int pos, const char *look) {
 struct ub_text_room_req r;
 memset(&r, 0, sizeof r);
 r.req = ++room_req_next; r.owner = owner; r.seq = seq; r.profile = UB_SUB_RP_SDR; r.plate = (uint8_t)plate; r.frame = (uint8_t)frame;
 r.sample = (uint8_t)sample; r.font_percent = fp; r.position = pos; r.look = look; r.look_n = look ? (uint32_t)strlen(look) : 0;
 ub_text_room_take(&r);
}
static void room_picture(uint32_t owner, unsigned seq, int plate) { room_pv(owner, seq, plate, 0, 1, 0, UB_SUB_ROOM_NO_POSITION, 0); }
static void room_off(void) { ub_text_room_take(0); }
static struct ub_text_room_shown room_shown(void) { struct ub_text_room_shown r; ub_text_room_shown(&r); return r; }
/* TEXT's channel of the one RAM log (the job's private /tmp: UB_LOG_FILE, platform/log/log.h) */
static int text_log_has(const char *what) {
 static char log[1 << 20];
 (void)ub_test_log_channel(UB_LOG_FILE, "text", log, sizeof log);
 return strstr(log, what) != 0;
}
static void room_test(void) {
 static const char yellow[] = "# the room's look\npreset = yellow\n";
 struct ub_text_room_facts rf;
 struct ub_text_room_shown sh;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 room_off();
 style_take(0, 122, -8);
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0; run(1200);
 /* the room's view (ROOM_ENGINE, the controller publishes it): profile unknown (no MOC on the host), TEXT, a canvas,
  * the pair installed */
 ub_text_env_step(&rf);
 CHECK(rf.profile == UB_SUB_RP_UNKNOWN && rf.subtitles == UB_SUB_RS_TEXT && rf.canvas == 1 && rf.style_epoch == 0x5eed);
 ref_look = 0; reference(108000, 0, 255);
 CHECK(!memcmp(screen, ref, 1920u * 1080u * 4u));
 /* a saved look (the room) and its new generation: the cue on screen restyles to it, and TEXT reports the pair it
  * installed (the controller's dump, ROOM_ENGINE) */
 style_take(yellow, 122, -8); run(60);
 CHECK(ub_text_ctl.look_epoch == 0x5eed && ub_text_ctl.look_generation == style_next - 1u);
 ref_look = yellow; reference((int64_t)media_ms * 90, 0, 255);
 CHECK(nonzero(ref) > 1000 && !memcmp(screen, ref, 1920u * 1080u * 4u));
 {   /* drawn by the styled path with the ROM font on ft213, not Classic's fail-safe */
  struct ub_st_stats st;
  memset(&st, 0, sizeof st); st.size = sizeof st;
  CHECK(!ub_text_lib.api->engine_stats(ub_text_lib.e, &st) && st.styled_layouts > 0 && !st.styled_fallbacks);
 }
 /* GREEN's live edit (a preview at 40 %) on the output's profile, then a cancel */
 ub_text_green(40); run(60);
 ref_bright = 40; reference((int64_t)media_ms * 90, 0, 255);
 CHECK(!memcmp(screen, ref, 1920u * 1080u * 4u));
 ub_text_green(-1); run(60); ref_bright = -1;
 reference((int64_t)media_ms * 90, 0, 255);
 CHECK(!memcmp(screen, ref, 1920u * 1080u * 4u));
 /* GREEN's COMMIT names the scope of its first preview (unknown output: [style]); no edit,
  * no scope */
 CHECK(ub_text_green_commit() == -1);
 ub_text_green(55); CHECK(ub_text_green_commit() == UB_ST_SCOPE_BASE); ub_text_green(-1); run(60);
 /* every generation handed is a new look, any uint32 included; the producer installs the newest pair at its next
  * step */
 {
  static const uint32_t gens[] = {999999999u, 1000000000u, 4294967295u, 1u};
  unsigned i;
  for (i = 0; i < 4; i++) {
   uint32_t sg = ub_text_ctl.style_gen;
   struct ub_style_topic t;
   memset(&t, 0, sizeof t); t.epoch = 0x5eed; t.generation = gens[i]; t.font_percent = 122; t.position = -8;
   ub_test_ctl_lock(); style_hand(&t, yellow, (uint32_t)strlen(yellow)); ub_test_ctl_unlock();
   CHECK(ub_text_ctl.style_gen != sg && bd.style.generation == gens[i]);
  }
  run(60);
  CHECK(ub_text_ctl.look_generation == 1u);
  ref_look = yellow; reference((int64_t)media_ms * 90, 0, 255);
  CHECK(!memcmp(screen, ref, 1920u * 1080u * 4u));
 }
 /* the room's preview: a grey plate with 2.39:1 bars and the two-line sample, Classic */
 {
  char pv[4096];
  uint32_t x, y, mismatch = 0;
  unsigned shown0;
  struct ub_st_style *st;
  struct ub_st_layout *l = 0;
  struct ub_st_surface s = {sizeof s, ref, 7680, 1920, 1080, UB_ST_FORMAT_ARGB32};
  struct ub_st_render_opts o = {sizeof o, 0, 0, UB_ST_RENDER_CLEAR};
  struct ub_st_rect rg[4];
  uint32_t n;
  shown0 = room_shown().count;
  room_pv(3, 5, 5, 2, 0, 122, -8, "preset = classic\n");
  run(300);
  ref_look = 0;
  st = ref_style(0, 255);
  memset(ref, 0, 1920u * 1080u * 4u);
  CHECK(!R->text_layout(re, st, ub_text_samples[0][1], &l) && !R->frame_render(re, l, &s, &o, rg, 4, &n));
  R->layout_free(l); R->style_free(st);
  for (y = 0; y < 1080; y++)
   for (x = 0; x < 1920; x++) {
    uint32_t bg = y < 138 || y >= 1080 - 138 ? 0xff000000u : 0xff808080u;
    uint32_t want = grey_over(((const uint32_t *)(const void *)ref)[y * 1920 + x], bg);
    if (!(((const uint32_t *)(const void *)ref)[y * 1920 + x] >> 24)) want = bg;
    mismatch += ((const uint32_t *)(const void *)screen)[y * 1920 + x] != want;
   }
  CHECK(mismatch == 0);
  sh = room_shown();   /* recorded for the controller's ROOM_SHOWN: the room's session and seq */
  CHECK(sh.count == shown0 + 1u && sh.owner == 3 && sh.seq == 5);
  /* a newer picture: the film plate, the film's own cue, transparent around it */
  room_pv(3, 6, 0, 0, 4, 0, UB_SUB_ROOM_NO_POSITION, yellow);
  run(300);
  ref_look = yellow; reference((int64_t)media_ms * 90, 0, 255);
  CHECK(nonzero(ref) > 1000 && !memcmp(screen, ref, 1920u * 1080u * 4u));
  /* another room takes over with the same seq and facts and another look (a reconnected apl_dispsrv starts its seq
   * again): the request's number names the picture, so it is made, drawn and recorded again */
  sh = room_shown();
  room_pv(5, 6, 0, 0, 4, 0, UB_SUB_ROOM_NO_POSITION, "preset = cinema-box\n");
  run(300);
  CHECK(room_shown().count == sh.count + 1u && room_shown().owner == 5);
  room_pv(3, 7, 0, 0, 4, 0, UB_SUB_ROOM_NO_POSITION, yellow);
  run(300);
  /* the room ends (ROOM_STOP): cleared, the film's cue in the saved look again; nothing more recorded */
  sh = room_shown();
  room_off();
  run(300);
  ref_look = yellow; reference((int64_t)media_ms * 90, 0, 255);
  CHECK(!memcmp(screen, ref, 1920u * 1080u * 4u) && !ub_text_room.active && room_shown().count == sh.count);
  /* the same seq of another session is another picture (the request's number names it): drawn and recorded again */
  room_pv(4, 6, 4, 0, 1, 0, UB_SUB_ROOM_NO_POSITION, 0);
  run(300);
  sh = room_shown();
  CHECK(sh.owner == 4 && sh.seq == 6);
  CHECK(((const uint32_t *)(const void *)screen)[10] == 0xff000000u);
  /* a bundled font arriving after load (the helper copies one every 10 s): registered
   * under its family by the engine's thread, the preview drawn and recorded again */
  {
   char fsrc[160], fdst[160];
   FILE *a, *z;
   size_t k;
   unsigned have0 = __atomic_load_n(&ub_text_fonts_have, __ATOMIC_ACQUIRE);
   uint32_t sg0, c0;
   CHECK(!(have0 & 1u));
   snprintf(fsrc, sizeof fsrc, "%s/n019th3g.ttf", font_dir);
   snprintf(fdst, sizeof fdst, "%sNotoSans-Regular.ttf", UB_ST_BUNDLED_FONT_PREFIX);
   CHECK((a = fopen(fsrc, "rb")) && (z = fopen(fdst, "wb")));
   while ((k = fread(pv, 1, sizeof pv, a)) > 0) CHECK(fwrite(pv, 1, k, z) == k);
   fclose(a); CHECK(!fclose(z));
   c0 = room_shown().count;
   sg0 = ub_text_ctl.style_gen;
   ub_text_env_step(&rf);
   CHECK(ub_text_ctl.style_gen != sg0);                 /* restyle asked once */
   sg0 = ub_text_ctl.style_gen; ub_text_env_step(&rf); CHECK(ub_text_ctl.style_gen == sg0);
   run(300);
   CHECK(__atomic_load_n(&ub_text_fonts_have, __ATOMIC_ACQUIRE) & 1u);
   sh = room_shown();
   CHECK(sh.count > c0 && sh.owner == 4 && sh.seq == 6);
   /* a look naming it draws with it (styled, not the fail-safe) */
   {
    struct ub_st_stats st0, st1;
    memset(&st0, 0, sizeof st0); st0.size = sizeof st0; st1 = st0;
    CHECK(!ub_text_lib.api->engine_stats(ub_text_lib.e, &st0));
    room_pv(4, 7, 4, 0, 1, 0, UB_SUB_ROOM_NO_POSITION, "preset = yellow\n[style]\nfont.family = bundled:NotoSans\n");
    run(300);
    CHECK(!ub_text_lib.api->engine_stats(ub_text_lib.e, &st1) && st1.styled_layouts > st0.styled_layouts && st1.styled_fallbacks == st0.styled_fallbacks);
   }
   unlink(fdst);
  }
  /* a look above what TEXT keeps: not taken, the room ends (the controller never reads more than a blob's 64 KiB) */
  {
   struct ub_text_room_req r;
   memset(&r, 0, sizeof r);
   r.req = ++room_req_next; r.owner = 4; r.seq = 8; r.profile = UB_SUB_RP_SDR; r.plate = 4; r.look = pv; r.look_n = UB_ENGINES_LOOK_MAX + 1u;
   ub_text_room_take(&r);
   run(300);
   CHECK(!ub_text_room.active && text_log_has("preview 8: its look is 65537 bytes: not drawn"));
  }
  /* a request stopped while its picture is being made: the late picture is never recorded (ROOM_STOP drops a later
   * render) */
  room_pv(4, 9, 6, 0, 1, 0, UB_SUB_ROOM_NO_POSITION, 0);
  c_room = room_shown().count;
  (void)ub_pres_step();        /* the presenter hands the request to the producer */
  room_off();
  run(300);
  CHECK(room_shown().count == c_room && !ub_text_room.active);
 }
 CHECK(hook_close() == 0);
 room_off();
 ref_look = 0;
 media_ms = -1;
 cases++;
}
/* A look saved while the cue of now is not on screen (the room's preview over it, the viewer's Off) shows on that
 * cue as soon as it comes back, not from the next cue: the cue's slot went back to READY, and the restyle treats a
 * READY slot that already covers now as due now, as the shown one. Playing: the room, then Off; paused: the room. */
static void restyle_hidden_cue_case(void) {
 static const char yellow[] = "# the room's look\npreset = yellow\n";
 int pass;
 for (pass = 0; pass < 3; pass++) {
  reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
  style_take(0, 122, -8);
  CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
  CHECK(ub_hook_set_display(0) == 0);
  media_ms = 0; media_paused = 0; run(1100);                   /* cue 1 (1.0-2.5 s) on screen, Classic */
  ref_look = 0; reference((int64_t)media_ms * 90, 0, 255);
  CHECK(nonzero(ref) > 1000 && !memcmp(screen, ref, 1920u * 1080u * 4u));
  if (pass == 2) media_paused = 1;
  if (pass == 1) { CHECK(ub_hook_set_display(1) == 0); run(100); CHECK(!nonzero(screen)); }   /* the viewer's Off */
  else { room_pv(3, 1, 4, 0, 1, 0, UB_SUB_ROOM_NO_POSITION, 0); run(200); CHECK(ub_text_room.active); }   /* the room's black plate */
  style_take(yellow, 122, -8); run(100);                        /* saved meanwhile: the new generation handed */
  if (pass == 1) CHECK(ub_hook_set_display(0) == 0); else room_off();   /* the cue comes back */
  run(60);
  CHECK(media_ms < 2500 && !ub_text_room.active);               /* still cue 1 */
  ref_look = yellow; reference((int64_t)media_ms * 90, 0, 255);
  CHECK(nonzero(ref) > 1000 && !memcmp(screen, ref, 1920u * 1080u * 4u));
  CHECK(hook_close() == 0);
  media_paused = 0;
 }
 room_off();
 ref_look = 0;
 media_ms = -1;
 cases++;
}
/* play_dat held by its owner (the player's srt thread reads it under the lock about once a
 * second): a switch made then must not lose settings */
static int held_fd = -1;
static void hold_playdat(int on) {
 if (on) { held_fd = open(lock_path, O_RDWR | O_CREAT, 0666); CHECK(held_fd >= 0 && !flock(held_fd, LOCK_EX)); }
 else { CHECK(!flock(held_fd, LOCK_UN)); close(held_fd); held_fd = -1; }
}
/* One external-subtitle product, every engine the same settings. Each switch, TEXT -> PGS
 * -> TEXT -> PGS, hands over the settings of now: the OPTIONS changes the player sent (Sync,
 * Size, Position), with play_dat not yet written (stock writes it after its Set_Attr) and
 * held by its owner during every switch (m1). */
/* Through the one presenter (ops mode) each switch is also one inside the playback: the old binding
 * released and the window cleared with one commit, kept (no second XOpenDisplay), the new engine bound under
 * a new bind_id; no slot of a retired session stays READY or SHOWN. */
/* a RELOAD / SELECT called white-box (the controller held): with the scope its admission would bind
 * (the candidate's checks need its playback and its deadline), as ctl_admit leaves it in bd.adm */
static int scoped_select(const char *path, int how) {
 int rc;
 if (ctl_bind(UB_LOAD_DEADLINE_MS, &bd.adm)) return -99;
 rc = engine_select(path, how); zero(&bd.adm, sizeof bd.adm);
 return rc;
}
static unsigned ops_opens;
static void ops_switched(uint32_t kind) {
 unsigned i;
 run(60);                                         /* the presenter steps through the switch */
 CHECK(ops_health().kind == kind && ops_health().bind_id == bd.pres_bound && ops_health().state == UB_P_ACTIVE);
 CHECK((unsigned)x_open_calls == ops_opens);      /* the window kept across the switch */
 for (i = 0; i < UB_TS_SLOTS; i++) {
  uint32_t st = ub_ts_state(&ub_text_q.slot[i]);
  CHECK(!((st == UB_TS_READY || st == UB_TS_SHOWN) && kind == UB_SRC_PGS));   /* TEXT released */
 }
 for (i = 0; i < UB_PGS_SLOTS; i++) {
  uint32_t st = ub_pgs_slot_state(&ub_pgs_prod.slot[i]);
  CHECK(!((st == UB_TS_READY || st == UB_TS_SHOWN) && (kind == UB_SRC_TEXT || ub_pgs_prod.slot[i].session != ub_pgs_ctl.gen)));
 }
}
static void handover_test(void) {
 int32_t sy[5] = {4, 0, 0, 0, 3}, sz[5] = {3, 0, 0, 2, 0}, ps[5] = {2, 0, 5, 0, 0};
 int rc;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
 media_ms = 0; run(50);
 CHECK(ub_hook_set_display(0) == 0); run(1400); CHECK(WIN_UP() && nonzero(screen) > 0 && ops_health().kind == UB_SRC_TEXT); ops_opens = (unsigned)x_open_calls;   /* cue 1 up */
 CHECK(ub_hook_set_attr(sy) == 0 && ub_hook_set_attr(sz) == 0 && ub_hook_set_attr(ps) == 0);
 hold_playdat(1);
 ub_test_ctl_lock(); rc = scoped_select("/mnt/usb/sub/movie.sup", SEL_RELOAD); ub_test_ctl_unlock();               /* TEXT own -> PGS */
 CHECK(rc == UB_OK && pgs_on() && !text_on() && sync_now() == 0 && ub_pgs_ctl.sync_ms == 0);   /* another file: its own D (none remembered: 0); since 6d D follows the
                                                                                * source on every switch, as a SELECT / RELOAD always did (replace_file) */
 ops_switched(UB_SRC_PGS); CHECK(nonzero(screen) == 0);                        /* TEXT's cue cleared by the switch */
 sy[4] = 4; CHECK(ub_hook_set_attr(sy) == 0);                                              /* Sync under PGS */
 ub_test_ctl_lock(); rc = scoped_select("/mnt/usb/sub/sub.srt", SEL_RELOAD); ub_test_ctl_unlock();                  /* PGS -> TEXT own */
 CHECK(rc == UB_OK && text_on() && !pgs_on());
 ops_switched(UB_SRC_TEXT);
 CHECK(ub_text_ctl.attrs[4] == 0 && ub_text_ctl.sync_ms == 0 && ub_text_ctl.attrs[3] == 2 && ub_text_ctl.attrs[2] == 5);   /* sub.srt's own D (none remembered) */
 sz[3] = 1; CHECK(ub_hook_set_attr(sz) == 0);                                              /* Size under TEXT */
 ub_test_ctl_lock(); rc = scoped_select("/mnt/usb/sub/movie.sup", SEL_RELOAD); ub_test_ctl_unlock();                 /* TEXT own -> PGS */
 CHECK(rc == UB_OK && pgs_on() && sync_now() == 0 && ub_pgs_ctl.sync_ms == 0);
 ops_switched(UB_SRC_PGS);
 hold_playdat(0);
 CHECK(ub_hook_session_end(0) == 0);
 {                                                /* the END: confirmed, the window released, every slot FREE */
  unsigned i;
  (void)ub_pgs_produce();
  CHECK(!WIN_UP() && ops_health().state == UB_P_IDLE && ops_health().end_done_seq == ops_health().end_seq && nonzero(screen) == 0);
  for (i = 0; i < UB_PGS_SLOTS; i++) CHECK(ub_pgs_slot_state(&ub_pgs_prod.slot[i]) == UB_TS_FREE);
 }
 bind_api();
 media_ms = -1;
 cases++;
}
/* waits for a thread at most ms; 1 when it ended */
struct worker { pthread_t t; int done; void (*fn)(void); };
static void *worker_main(void *w) { ((struct worker *)w)->fn(); __atomic_store_n(&((struct worker *)w)->done, 1, __ATOMIC_RELEASE); return 0; }
static int worker_ended_within(struct worker *w, unsigned ms) {
 unsigned i;
 for (i = 0; i < ms && !__atomic_load_n(&w->done, __ATOMIC_ACQUIRE); i++) usleep(1000);
 return __atomic_load_n(&w->done, __ATOMIC_ACQUIRE);
}
static const int32_t *player_rec;
static void player_fn(void) { (void)ub_hook_set_attr(player_rec); }
static int switch_rc;
static void text_select_fn(void) { ub_test_ctl_lock(); switch_rc = scoped_select("/mnt/usb/sub/sub.srt", SEL_RELOAD); ub_test_ctl_unlock(); }
/* PGS ->
 * TEXT, the settings read; an OPTIONS Sync then: TEXT must get it (fails with the settings lock
 * made a no-op). */
static void race_test(void) {
 static const int32_t sync7[5] = {4, 0, 0, 0, 7};
 struct worker p, h;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
 { int32_t whole[5] = {0, 0, 8, 0, 0}; CHECK(ub_hook_set_attr(whole) == 0); }   /* the player's record after Open */
 ub_test_ctl_lock(); CHECK(scoped_select("/mnt/usb/sub/movie.sup", SEL_RELOAD) == UB_OK); ub_test_ctl_unlock();
 CHECK(pgs_on() && sync_now() == 0);
 media_ms = 0; run(60); CHECK(ops_health().kind == UB_SRC_PGS);   /* PGS bound before the race */
 gate2_reset(&g_switch); memset(&p, 0, sizeof p); memset(&h, 0, sizeof h);
 ub_test_switch_seam = switch_seam;
 h.fn = text_select_fn; player_rec = sync7; p.fn = player_fn;
 CHECK(!pthread_create(&h.t, 0, worker_main, &h));
 gate2_wait_at(&g_switch);                                          /* the settings read, TEXT not started */
 ub_test_switch_seam = 0;
 CHECK(!pthread_create(&p.t, 0, worker_main, &p));
 (void)worker_ended_within(&p, 200);                                /* with the lock it waits for TEXT */
 gate2_release(&g_switch);
 pthread_join(h.t, 0); pthread_join(p.t, 0);
 CHECK(switch_rc == UB_OK && text_on() && ub_text_ctl.sync_ms == 7000 && ub_text_ctl.attrs[4] == 0 && bd.settings.rec[4] == 0 && sync_now() == 7000);
 run(60); CHECK(ops_health().kind == UB_SRC_TEXT && ops_health().bind_id == bd.pres_bound);   /* PGS -> TEXT bound after the race */
 CHECK(ub_hook_session_end(0) == 0);
 CHECK(!WIN_UP() && ops_health().state == UB_P_IDLE);
 cases++;
}
/* The 60 Hz soak round: the typical glyphs are warm after a restyle (a catch-up
 * after a seek prepares without a cache miss); a clear 20 ms before the next cue is not
 * sent on its own (the next cue's commit clears it), one 500 ms before is; the window stays
 * mapped through a 5 s gap, so a catch-up after a seek does not pay the map. */
static void soak60_test(void) {
 int32_t large[5] = {0, 0, 8, 2, 0};
 struct ub_st_stats st0, st1;
 unsigned clears0, merged0; int maps0;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/gap.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0; run(1200);                    /* cue A (1.0-2.0 s) shown */
 CHECK(ub_text_p.charset && !ub_text_p.warm_set);             /* the typical set warmed at load */
 clears0 = TS(c.clears); merged0 = TS(merged);
 run(1500);                                                  /* through B's start at 2.02 s: */
 CHECK(TS(c.clears) == clears0);                        /* A's end was not a commit of its own */
 run(3300 - 2700);                                            /* B ends 3.0 s; C at 3.5 s is 500 ms on */
 CHECK(TS(c.clears) == clears0 + 1);                    /* that clear went out */
 run(4020 - 3300);                                            /* C 3.5-4.0 s; D at 4.03 s is 30 ms on, more than the lead: */
 CHECK(TS(c.clears) == clears0 + 1 && nonzero(screen) > 0);   /* past C's end the catch-up holds C */
 run(4100 - 4020);                                            /* until D's planned commit */
 CHECK(TS(c.clears) == clears0 + 1 && TS(merged) == merged0 + 2);   /* A's and C's ends merged */
 run(4600 - 4100);                                            /* D ends 4.5 s; E at 4.545 s is 45 ms on: past two */
 CHECK(TS(c.clears) == clears0 + 2 && TS(merged) == merged0 + 2);   /* 60 Hz frames (no grid yet), so cleared */
 run(5200 - 4600);                                            /* E ends 5.0 s; F at 5.07 s is 70 ms on: */
 CHECK(TS(c.clears) == clears0 + 3 && TS(merged) == merged0 + 2);   /* cleared */
 run(5000);                                                   /* 5 s with nothing */
 CHECK(mapped);                                               /* still mapped */
 {
  uint32_t w0 = ub_text_p.warm_sets;
  CHECK(ub_hook_set_attr(large) == 0); run(1000);             /* a restyle (new size) re-arms the warm-up */
  CHECK(!ub_text_p.warm_set && ub_text_p.warm_sets == w0 + 1);   /* the typical set again, in the new size, in idle time */
 }
 memset(&st0, 0, sizeof st0); st0.size = sizeof st0; st1 = st0;
 CHECK(!ub_text_lib.api->engine_stats(ub_text_lib.e, &st0));
 maps0 = map_calls;
 seek_to(2500); run(60);                                      /* into B, Large: a catch-up */
 CHECK(!ub_text_lib.api->engine_stats(ub_text_lib.e, &st1));
 CHECK(nonzero(screen) > 0 && map_calls == maps0);            /* shown without a map */
 CHECK(st1.cache_misses == st0.cache_misses && st1.cache_used == st0.cache_used);   /* nothing new for the cache: warm */
 CHECK(hook_close() == 0);
 media_ms = -1;
 cases++;
}

/* The output profile at 60 Hz (24p Output Off; on the player, fw 1.82 with Helper): mocserver answered HdrInfo 0
 * for one query about every 4 s while the output stayed SDR, and each 0 used to restyle and redraw the cue on
 * screen (twice: to unknown and back). Replayed through the real observer (output_observer.h) and TEXT's
 * environment step, with the player's answers per 1 s query: the first answer 0 (playback starting, as at 24p),
 * then 1, the FrameRate 3 (24p Automatic) changing to 2 (Off) during playback, then 0 at the queries the log
 * shows (9, 13, 17, 25, 30 ... 62 s after the first 1). A steady SDR output never restyles, redraws or drops a
 * cue, and ROOM_ENGINE's profile stays SDR; a real change to HDR (an HDR10+ disc output as PQ, HdrInfo 8) restyles
 * once and redraws the cue on screen once, keeps HDR through a 0, and the change back restyles once; Dolby Vision
 * (10) is the DV profile, kept through a 0, and DV converted to SDR (12) is SDR. */
static int obs60_hdr = 0, obs60_rate = 3;   /* what the fake mocserver holds: HdrInfo 0x104, FrameRate 0x9b */
static int obs60_moc(void *pairs, int count) {
 struct { uint16_t key; int16_t value; } *p = pairs;
 int i;
 for (i = 0; i < count; i++)
  p[i].value = (int16_t)(p[i].key == 0x104 ? obs60_hdr : p[i].key == 0x9b ? obs60_rate : p[i].key == 0x9a ? 7 : 0x5a5a);
 return 0;
}
/* the observer's lines for an answer of 0 in TEXT's channel so far */
static unsigned obs60_zero_lines(void) {
 static char log[1 << 20];
 const char *p = log;
 unsigned n = 0;
 (void)ub_test_log_channel(UB_LOG_FILE, "text", log, sizeof log);
 while ((p = strstr(p, "output profile: HdrInfo 0 (no valid output state)"))) { n++; p++; }
 return n;
}
/* one second of playback: the observer's passes every 500 ms (its HdrInfo query once a second), then the
 * controller's environment step; the room's view must say what the snapshot says */
static void obs60_second(struct ub_text_room_facts *rf) {
 run(500); (void)ub_obs_step(sim_ms, 1, 1);
 run(500); (void)ub_obs_step(sim_ms, 1, 1);
 ub_text_env_step(rf);
}
static void obs60_profile_test(void) {
 static const unsigned zero_at[] = {9, 13, 17, 25, 30, 34, 38, 42, 46, 50, 54, 58, 62};   /* queries after the first 1 */
 struct ub_text_room_facts rf;
 struct ub_output_snap o;
 uint32_t sg0, rev0, drop0, c0, k0;
 unsigned s, z = 0, queries, zl0;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 ub_obs_reset(obs60_moc); obs60_hdr = 0; obs60_rate = 3;
 CHECK(ub_hook_open("/mnt/usb/sub/obs60.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0;
 sg0 = ub_text_ctl.style_gen; zl0 = obs60_zero_lines();
 obs60_second(&rf); obs60_second(&rf);                           /* the first answers: 0, nothing known */
 CHECK(!ub_obs_read(&o) && !o.hdr_valid && rf.profile == UB_SUB_RP_UNKNOWN && ub_text_ctl.style_gen == sg0);
 CHECK(text_log_has("output profile: HdrInfo 0 (no valid output state): the profile stays unknown") && obs60_zero_lines() == zl0 + 1);
 obs60_hdr = 1; obs60_second(&rf);                               /* then 1: SDR, drawn as before (unknown is SDR) */
 CHECK(!ub_obs_read(&o) && o.hdr_valid && o.hdr_profile == UB_PROFILE_SDR && rf.profile == UB_SUB_RP_SDR);
 CHECK(ub_text_ctl.style_gen == sg0);                            /* no restyle for the same look */
 rev0 = o.rev; drop0 = __atomic_load_n(&ub_text_dropped_late, __ATOMIC_RELAXED); c0 = TS(c.commits); k0 = TS(c.clears);
 queries = 0;
 for (s = 1; s <= 64; s++) {                                     /* query s after the first 1 */
  if (s == 5) obs60_rate = 2;                                     /* 24p Output Off during playback: 60 Hz */
  obs60_hdr = z < sizeof zero_at / sizeof zero_at[0] && zero_at[z] == s ? (z++, 0) : 1;
  obs60_second(&rf);
  queries++;
  CHECK(!ub_obs_read(&o) && o.hdr_valid && o.hdr_profile == UB_PROFILE_SDR && o.rev == rev0 + (s >= 5));   /* the rate's change only */
  CHECK(rf.profile == UB_SUB_RP_SDR && ub_text_ctl.style_gen == sg0);
 }
 CHECK(z == sizeof zero_at / sizeof zero_at[0] && o.rate_code == 2 && obs60_zero_lines() == zl0 + 2);   /* the 0s: one line */
 CHECK(__atomic_load_n(&ub_text_dropped_late, __ATOMIC_RELAXED) == drop0 && TS(c.dropped) == 0);
 /* every commit a cue's own (one show, one clear per 2 s cue): no catch-up redraw */
 CHECK(TS(c.commits) - c0 == queries / 2 && TS(c.clears) - k0 == queries / 2);
 /* a real change to HDR (an HDR10+ disc the player outputs as PQ: HdrInfo 8) while a cue is on screen: one
  * restyle, the cue redrawn once */
 while ((media_ms % 2000) < 1100 || (media_ms % 2000) >= 1300) run(10);   /* inside a cue (1.0-2.5 s of each 2 s) */
 c0 = TS(c.commits); k0 = TS(c.clears);
 obs60_hdr = 8; run(1000); (void)ub_obs_step(sim_ms, 1, 1); ub_text_env_step(&rf);
 CHECK(!ub_obs_read(&o) && o.hdr_profile == UB_PROFILE_HDR && rf.profile == UB_SUB_RP_HDR && ub_text_ctl.style_gen == sg0 + 1);
 run(100);
 CHECK(TS(c.commits) == c0 + 1 && TS(c.clears) == k0 && nonzero(screen) > 0);   /* the catch-up of that cue */
 obs60_hdr = 0; obs60_second(&rf);                               /* a 0 keeps HDR */
 obs60_hdr = 8; obs60_second(&rf); obs60_second(&rf);
 CHECK(!ub_obs_read(&o) && o.hdr_profile == UB_PROFILE_HDR && rf.profile == UB_SUB_RP_HDR && ub_text_ctl.style_gen == sg0 + 1);
 CHECK(obs60_zero_lines() == zl0 + 3);                           /* again once, for the HDR10 kept */
 obs60_hdr = 1; obs60_second(&rf);                               /* back to SDR: once */
 CHECK(rf.profile == UB_SUB_RP_SDR && ub_text_ctl.style_gen == sg0 + 2);
 obs60_second(&rf); CHECK(ub_text_ctl.style_gen == sg0 + 2);
 /* a Dolby Vision output (10): the DV profile, once; a 0 keeps it; DV converted to SDR (12): SDR, once */
 obs60_hdr = 10; obs60_second(&rf);
 CHECK(!ub_obs_read(&o) && o.hdr_profile == UB_PROFILE_DV && rf.profile == UB_SUB_RP_DV && ub_text_ctl.style_gen == sg0 + 3);
 obs60_hdr = 0; obs60_second(&rf);
 CHECK(rf.profile == UB_SUB_RP_DV && ub_text_ctl.style_gen == sg0 + 3 && obs60_zero_lines() == zl0 + 4);
 obs60_hdr = 12; obs60_second(&rf);
 CHECK(rf.profile == UB_SUB_RP_SDR && ub_text_ctl.style_gen == sg0 + 4);
 CHECK(hook_close() == 0);
 media_ms = -1;
 obs60_hdr = 0; obs60_rate = 3; ub_obs_reset(0);
 cases++;
}
/* The start's clock (as on the player, TEXT own): the file's parse (100-400 ms on the player) runs inside the
 * producer step that read the clock, and the first cue after a start keeps the cold-start exception.
 *   past     a cue that ended during the parse is not prepared and not counted dropped (the step plans from
 *            the clock after the parse; from the one before it, it was prepared and dropped as too late);
 *   catch-up a cue still running after the parse, with its tail left, is shown at once, not late;
 *   cold     an empty gap prepared first leaves the epoch's cold start to its first cue: that cue ready
 *            late (a producer stall between the gap's preparation and its publication) is not late.
 *   unbound  the past case while no engine is bound (the clock thread refreshes no copy meanwhile).
 * The presenter's counters are each session's own (ub_text_src_bind). */
static int64_t slow_ms;
static void slow_step(void) {     /* slow_ms of playback pass inside the step; the clock thread's samples go on */
 int64_t k;
 for (k = 20; k <= slow_ms; k += 20) { sim_ms += 20; clock_in((uint64_t)(media_ms + k) * 45u, sim_ms, 1); }
 last_sample = sim_ms;
}
static int cue2_shown(void) {    /* fresh.srt's cue 2 (3.0-4.0 s) is what the presenter shows */
 const struct ub_ts_slot *s = TS(shown) >= 0 ? &ub_text_q.slot[TS(shown)] : 0;
 return s && s->n && s->link.end == 4000 * 90 && nonzero(screen) > 1000;
}
static int gap_cold;
static void gap_stall(void) { gap_cold = ub_text_p.plan.cold; slow_step(); }   /* after the gap's preparation */
static void start_clock_test(void) {
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 /* past: cue 1 (1.0-1.2 s) ends during a 300 ms parse that starts at 1.0 s */
 CHECK(ub_hook_open("/mnt/usb/sub/fresh.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_paused = 0; seek_to(1000);
 slow_ms = 300; read_hook = slow_step;
 run(1);
 CHECK(!read_hook && media_ms >= 1300 && ub_text_p.active);   /* the parse ran, 300 ms long */
 CHECK(ub_text_dropped_late == 0);                             /* cue 1 past: not prepared, so not dropped */
 run((uint64_t)(3100 - media_ms));
 CHECK(cue2_shown());                                         /* cue 2 on time */
 CHECK(TS(c.commits) == 1 && TS(c.late) == 0 && ub_text_dropped_late == 0);
 CHECK(hook_close() == 0);
 /* catch-up: a start at 3.2 s, the parse until 3.5 s; cue 2 (until 4.0 s) shown at once */
 CHECK(ub_hook_open("/mnt/usb/sub/fresh.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 seek_to(3200);
 read_hook = slow_step;
 run(1);
 CHECK(!read_hook && media_ms >= 3500);
 run(20);
 CHECK(cue2_shown());
 CHECK(TS(c.commits) == 1 && TS(c.late) == 0 && ub_text_dropped_late == 0);
 CHECK(hook_close() == 0);
 /* cold: a start at 2.7 s in the gap; the gap prepared, then 400 ms before its publication: cue 2 (from
  * 3.0 s) ready 100 ms after due, the epoch's first cue */
 CHECK(ub_hook_open("/mnt/usb/sub/fresh.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 seek_to(2700);
 slow_ms = 400; ub_text_publish_hook = gap_stall;
 run(1);
 CHECK(!ub_text_publish_hook && media_ms >= 3100);
 run(20);
 CHECK(cue2_shown());
 CHECK(TS(c.commits) == 1 && TS(c.late) == 0);               /* the epoch's first cue: cold, not late */
 CHECK(gap_cold && !ub_text_p.plan.cold);                     /* the gap took nothing of the cold start, the cue took it */
 CHECK(ub_text_dropped_late == 0);
 CHECK(hook_close() == 0);
 /* unbound: TEXT parses while the controller binds no engine (start_engine between TEXT's start and the
  * engine's publication, controller.c, after the old engine's stop on a first Open or PGS -> TEXT). The clock
  * thread then tells no engine of its snapshots (clock.c clock_publish), so TEXT's copy is the one of the step's
  * first read; only the refresh after the parse takes the newer one: past as above, nothing dropped */
 CHECK(ub_hook_open("/mnt/usb/sub/gone.srt") == 3 && !eng_now() && ub_life_live_gen());   /* a playback, no engine */
 CHECK(!ub_text_start_ms("/mnt/usb/sub/fresh.srt", UB_TEXT_OWN, 255, 0, 0));
 seek_to(1000); slow_ms = 300; read_hook = slow_step;
 run(1);
 CHECK(!read_hook && !eng_now() && ub_text_p.active && media_ms >= 1300);
 CHECK(ub_text_dropped_late == 0 && ub_text_p.plan.chain == 3000 * 90);   /* planned from 1.3 s: the gap, then cue 2 */
 ub_text_stop("test: unbound");
 CHECK(ub_hook_session_end(0) == 0);
 media_ms = -1;
 cases++;
}
/* The held clear at its edges, TEXT own mode. */
static int warm_fail_calls;
static int warm_fail(struct ub_st_engine *e, const struct ub_st_style *st, const struct ub_st_subs *subs, uint32_t budget_us) {
 (void)e; (void)st; (void)subs; (void)budget_us;
 warm_fail_calls++;
 return -5;
}
static int stop_half_armed;
static unsigned stop_half_updates;
static void stop_half(void) {                    /* TEXT's Stop, first half (as another thread would) */
 if (!stop_half_armed || TS(commit_content)) return;
 stop_half_armed = 0; stop_half_updates = updates;
 pthread_mutex_lock(&ub_text_ctl.lock);
 if (!++ub_text_ctl.gen) ub_text_ctl.gen = 1;
 ub_text_ctl.want = 0;
 pthread_mutex_unlock(&ub_text_ctl.lock);
}
static unsigned rv_calls, rv_wait;
static int rv_aimed;
static void (*ops_wait_real)(void *, const struct ub_rect *, unsigned, int64_t);
static void ops_wait_bump(void *p, const struct ub_rect *w, unsigned n, int64_t frame) {
 if (rv_calls++ == 0) {
  uint64_t t0 = sim_ms;
  rv_aimed = pres_drt.locked && pres_drt.plan_ms > (int64_t)sim_ms;   /* an aimed plan with a wait ahead */
  ub_vsg.rev++;
  ops_wait_real(p, w, n, frame);
  rv_wait = (unsigned)(sim_ms - t0);
 } else ops_wait_real(p, w, n, frame);
}
static int64_t pause_at = -1;
static void deliver_pause(void) {              /* a pause sample from the player, once */
 if (pause_at < 0) return;
 media_ms = pause_at; media_paused = 1; pause_at = -1;
 clock_in((uint64_t)media_ms * 45u, sim_ms, 0); last_sample = sim_ms;
}
static void held_clear_test(void) {
 int32_t large[5] = {0, 0, 8, 2, 0}, std[5] = {3, 0, 0, 1, 0};
 unsigned c0, k, unmapped = 0;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/held.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0; run(880);
 /* the last sample at 880 ms; A ends at 1000 ms, B starts at 1030 ms (its
  * clear held for B); the samples stop, so the clock is stale from 1001 ms,
  * before B's wake: the held clear goes out once its due has passed */
 c0 = TS(c.clears);
 stall_until = sim_ms + 300; stall_coarse = 0;
 run(100);                                                    /* 980 ms: A, its clear held */
 CHECK(nonzero(screen) > 0 && TS(merge_to) == 1030 * 90 && TS(c.clears) == c0);
 run(25);                                                     /* 1005 ms: stale since 1001 */
 CHECK(!ub_sc_playing(&ck.clk.est, sim_ms) && nonzero(screen) == 0 && TS(c.clears) == c0 + 1 && TS(merge_to) < 0);
 CHECK(TS(shown_for) == 1000 * 90);                    /* its boundary committed: the stale clock cannot bring A back */
 run(100);                                                    /* 1105 ms: still stalled */
 CHECK(!ub_sc_playing(&ck.clk.est, sim_ms) && nonzero(screen) == 0 && TS(shown_for) == 1000 * 90);
 run(250);                                                    /* samples again from 1180 ms: B */
 CHECK(nonzero(screen) > 0);
 /* a delayed step: A3 (3.0-3.5 s) on screen, the presenter not scheduled for
  * 160 ms; it misses B3 (3.55-3.6 s) and wakes in the empty link before C3
  * (3.62 s): A3 ended 110 ms ago, so it is not held for C3 */
 run((uint64_t)(3450 - media_ms));
 CHECK(nonzero(screen) > 0);
 sim_ms += 160; media_ms += 160;
 run(5);
 CHECK(nonzero(screen) == 0);
 run(100);
 CHECK(nonzero(screen) > 0);                                  /* C3 */
 /* a restyle of R1 (5.0-5.5 s) while its clear is held for R2 (5.52 s):
  * "merged" counts R2's commit only */
 run((uint64_t)(5300 - media_ms));
 {
  uint32_t m0 = TS(merged);
  c0 = TS(c.clears);
  CHECK(TS(merge_to) == 5520 * 90);
  CHECK(ub_hook_set_attr(large) == 0); run(100);
  CHECK(TS(merged) == m0 && nonzero(screen) > 0);
  run((uint64_t)(5600 - media_ms));
  CHECK(TS(merged) == m0 + 1 && TS(c.clears) == c0);
 }
 /* the library fails the warm-up: logged, not counted, and it stops */
 {
  static struct ub_subtext_api failing;
  const struct ub_subtext_api *real = ub_text_lib.api;
  uint32_t w0 = ub_text_p.warm_sets;
  failing = *real; failing.warm_glyphs = warm_fail; warm_fail_calls = 0;
  ub_text_lib.api = &failing;
  CHECK(ub_hook_set_attr(std) == 0); run(500);
  ub_text_lib.api = real;
  CHECK(warm_fail_calls >= 1 && !ub_text_p.warm_set && !ub_text_p.warm_more && ub_text_p.warm_sets == w0);
 }
 /* R2 ends at 6.0 s; the next cue is at 36.3 s: at the 30 s idle deadline (36 s)
  * that cue is prepared and inside the pre-map horizon, so the window stays */
 run((uint64_t)(6100 - media_ms));
 CHECK(mapped && nonzero(screen) == 0);
 {
  int maps0 = map_calls;
  for (k = 0; media_ms < 36500; k++) { run(50); if (!mapped) unmapped++; }
  CHECK(!unmapped && map_calls == maps0 && nonzero(screen) > 0);
 }
 /* a 24p grid inherited after a rate change: a 45 ms gap (9.0 -> 9.045 s of
  * the 50 s cues) is still more than two 60 Hz frames, so its clear goes out */
 seek_to(49900); run(50);
 ub_vsg_reset();
 ub_vsg.locked = 1; ub_vsg.rate = 23.976; ub_vsg.period = 1000.0 / 23.976; ub_vsg.ref = (int64_t)sim_ms;
 c0 = TS(c.clears);
 /* B2: the clear at 50.5 s is planned on this grid's revision; the grid
  * moves on before its send (a relock, a firmware change): it goes out
  * untimed, with no planned wait and no vote */
 rv_calls = 0; rv_aimed = 0; rv_wait = 1u << 30;
 ops_wait_real = pres_drt.rt.wait_send; pres_drt.rt.wait_send = ops_wait_bump;
 run((uint64_t)(50700 - media_ms));
 pres_drt.rt.wait_send = ops_wait_real;
 CHECK(TS(c.clears) == c0 + 1 && nonzero(screen) > 0);
 CHECK(rv_calls >= 2 && rv_aimed && rv_wait == 0);
 ub_vsg_reset(); memset(&pres_drt.k[UB_SRC_TEXT].lead, 0, sizeof pres_drt.k[UB_SRC_TEXT].lead);
 /* a Stop's first half (session gone, ticket revoked) between a clear's choice
  * and its submit: nothing goes out after Stop, clears included */
 {
  unsigned u0;
  run((uint64_t)(50980 - media_ms));                         /* E2 (50.545-51.0 s) up, its clear at 51.0 s next */
  CHECK(nonzero(screen) > 0);
  stop_half_armed = 1; ub_text_submit_hook = stop_half;   /* inside the source's still(), before the authorisation */
  run(60);
  ub_text_submit_hook = 0;
  u0 = stop_half_updates;
  CHECK(!stop_half_armed && updates == u0);                  /* nothing sent after the revoke */
  ub_text_stop("test");
  ops_settle();                                               /* the playback's END: confirmed */
  CHECK(!WIN_UP());
  CHECK(ub_hook_open("/mnt/usb/sub/held.srt") == 0 && text_on());   /* again, for what follows */
  CHECK(ub_hook_set_display(0) == 0);
 }
 /* the same stall, but a pause sample (media 60.99 s, inside A2) arrives
  * between the presenter choosing to release the held clear and its submit:
  * the clear does not go out and A2 stays */
 seek_to(60300); run((uint64_t)(60880 - media_ms));
 c0 = TS(c.clears);
 {
  uint32_t stale0 = TS(stale);
  stall_until = sim_ms + 300; stall_coarse = 0;
  run(100);                                                   /* 60.98 s: A2, its clear held for B2 */
  CHECK(nonzero(screen) > 0 && TS(merge_to) == 61030 * 90);
  pause_at = 60990; ub_text_submit_hook = deliver_pause;
  run(25);
  ub_text_submit_hook = 0;
  CHECK(pause_at < 0 && media_paused && TS(stale) == stale0 + 1 && TS(c.clears) == c0);
  CHECK(nonzero(screen) > 0);                                 /* A2 shown again at the paused moment */
  run(300);
  CHECK(nonzero(screen) > 0 && TS(c.clears) == c0);    /* and stays while paused */
  media_paused = 0; clock_in((uint64_t)media_ms * 45u, sim_ms, 1); last_sample = sim_ms;
  run(1);                                                     /* the first step after the resume sample (M4): */
  CHECK(nonzero(screen) > 0 && TS(c.clears) == c0);    /* A2 stays, the disarmed clear is not sent early */
  run(199);                                                   /* playing again: B2 */
  CHECK(nonzero(screen) > 0 && media_ms > 61030);
 }
 CHECK(hook_close() == 0);
 media_ms = -1;
 cases++;
}
/* A file with no cue offers no Last/Next line (the core enables it from line_ready). */
/* The ROM's CJK fallback through TEXT (own, Classic): the producer maps ZYXiHei once,
 * read-only, and registers it in place; a CJK cue then draws its ideographs (Classic's
 * F015T has none); the pixels themselves are checked in subtext_api_test (Classic CJK
 * equals Classic drawn with ZYXiHei as its own font). */
static unsigned text_log_count(const char *what) {
 static char log[1 << 20];
 unsigned k = 0;
 const char *p;
 (void)ub_test_log_channel(UB_LOG_FILE, "text", log, sizeof log);
 for (p = log; (p = strstr(p, what)); p++) k++;
 return k;
}
/* TEXT's latest record (in RAM: the controller publishes it as ENC_OFFER) */
static int choice_read(struct ub_enc_choice *r) { return ub_text_choice_now(r, 0) != 0; }
static int outcome_after(uint32_t t, uint64_t ms) { run(ms); return ub_text_choice_outcome(t); }
static uint32_t hook_ticket, hook_ticket2;
static unsigned char hook_key[32];
static void cancel_hook(void) { ub_text_choice_cancel(hook_ticket); }          /* the core's deadline, mid re-read */
static void overtake_hook(void) { CHECK(ub_text_choose_encoding(hook_key, UB_ST_ENC_CP1250, 0, 0, play_gen(), &hook_ticket2) == 0); }
/* The encoding chooser, per file (UB_SUB_SET_ENCODING): the record for
 * every file and session; a choice reads that file again (applied, refused with the old
 * text kept, gone when overtaken); "Not now" is Auto at once; the file's choice comes back
 * when it is opened again (this process's memory, the stick's entry by key); the next file
 * reads its own; a file that did not parse opens with a new choice. */
/* Classic's height saved in the Subtitle Configurator holds for the rest of
 * the film (it snapped back: the status's position was read and dropped). A save with
 * another height moves the cue; a size record after it keeps that height; the player's
 * own Position record still wins after that. */
static int top_row(void) { uint32_t y, x; for (y = 0; y < 1080; y++) for (x = 0; x < 1920; x++) if (((const uint32_t *)(const void *)screen)[y * 1920 + x]) return (int)y; return -1; }
static void classic_height_test(void) {
 int y0, y1, y2;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 style_take(0, 122, -8);   /* the film's own height: the baseline */
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0; run(1300);
 y0 = top_row();
 CHECK(y0 > 0 && bd.style.pos_seen && bd.style.pos_last == -8);
 style_take(0, 122, 6); run(60);   /* the Configurator saved height 6 */
 y1 = top_row();
 CHECK(ub_text_ctl.attrs[2] == -6 && y1 > 0 && y1 != y0);
 { int32_t sz[5] = {3, 0, 0, 1, 0}; CHECK(ub_hook_set_attr(sz) == 0); } run(60);   /* a size record: the height stays */
 CHECK(ub_text_ctl.attrs[2] == -6);
 style_take(0, 125, 6); run(60);  /* another save, same height: nothing moves */
 CHECK(ub_text_ctl.attrs[2] == -6);
 /* the controller keeps the saved height too: a RELOAD in the same playback starts TEXT with it
  * (it came back as the film's -8) */
 CHECK(bd.settings.rec[2] == -6);
 ub_test_ctl_lock(); CHECK(scoped_select("/mnt/usb/sub/sub.srt", SEL_RELOAD) == UB_OK); ub_test_ctl_unlock(); run(1300);
 CHECK(text_on()); CHECK(ub_text_ctl.attrs[2] == -6); CHECK(top_row() > 0);
 { int32_t ps[5] = {2, 0, 4, 0, 0}; CHECK(ub_hook_set_attr(ps) == 0); } run(60);   /* the player's Position record: it wins */
 y2 = top_row();
 CHECK(ub_text_ctl.attrs[2] == 4 && y2 != y1);
 ub_test_ctl_lock(); CHECK(scoped_select("/mnt/usb/sub/sub.srt", SEL_RELOAD) == UB_OK); ub_test_ctl_unlock(); run(1300);   /* ... also after a RELOAD */
 CHECK(text_on() && ub_text_ctl.attrs[2] == 4 && bd.settings.rec[2] == 4);
 /* saved heights 0 and negative */
 style_take(0, 125, 0); run(60);
 CHECK(ub_text_ctl.attrs[2] == 0 && bd.settings.rec[2] == 0);
 style_take(0, 125, -5); run(60);
 CHECK(ub_text_ctl.attrs[2] == 5 && bd.settings.rec[2] == 5);
 CHECK(ub_hook_close() == 0); run(10);
 media_ms = -1;
 cases++;
}
/* engine_completion (commit C): a choice's outcome and its install are decided by one liveness
 * read, in ub_text_choice_done_locked. E1 while TEXT re-reads (the reparse seam: after the first validity check,
 * before the parse): the outcome GONE and nothing installed (the epoch, the cues, the encoding, the choice in force
 * unchanged) and nothing remembered, for an APPLIED and for a parse's REFUSED; the same choices live: kept. */
static void e1_now(void) { life_lock(); life.state = UB_LIFE_ENDING; life.ended_gen = life.gen; life_publish_locked(); life_unlock(); }
static void e1_back(void) { life_lock(); life.state = UB_LIFE_ACTIVE; life_publish_locked(); life_unlock(); }
static void engine_completion_test(void) {
 struct ub_enc_choice rc;
 unsigned char key[32];
 uint32_t t, bom, e0, cues, chosen, stored, forced0;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 unlink(UB_TEXT_ENC_CHOICE_FILE);
 memset(ub_text_enc_mem, 0, sizeof ub_text_enc_mem);
 CHECK(ub_hook_open("/mnt/usb/sub/pl1250.srt") == 0 && text_on());
 media_ms = 0; media_paused = 0; run(100);
 CHECK(text_encoding(&bom) == UB_ST_ENC_CP1250 && choice_read(&rc)); memcpy(key, rc.key, 32);
 e0 = ub_text_ctl.epoch; cues = ub_text_ctl.cues; chosen = ub_text_ctl.chosen; forced0 = ub_text_p.forced;
 /* a re-read that would apply: E1 during it, GONE, nothing installed or remembered (forced_after_gone: nor the reading in
  * force for a later charcode re-parse) */
 CHECK(ub_text_choose_encoding(key, UB_ST_ENC_ISO8859_2, 0, 0, play_gen(), &t) == 0);
 ub_text_reparse_hook = e1_now;
 (void)ub_text_produce();
 CHECK(!ub_text_reparse_hook && ub_text_choice_outcome(t) == UB_TEXT_CHOICE_GONE);
 CHECK(ub_text_ctl.epoch == e0 && ub_text_ctl.cues == cues && ub_text_ctl.chosen == chosen && text_encoding(&bom) == UB_ST_ENC_CP1250 &&
       !ub_text_enc_stored(key, &stored) && ub_text_p.forced == forced0);
 e1_back();
 /* a re-read that does not parse: E1 during it, GONE (not REFUSED) */
 CHECK(ub_text_choose_encoding(key, UB_ST_ENC_UTF16LE, 0, 0, play_gen(), &t) == 0);
 ub_text_reparse_hook = e1_now;
 (void)ub_text_produce();
 CHECK(!ub_text_reparse_hook && ub_text_choice_outcome(t) == UB_TEXT_CHOICE_GONE && text_encoding(&bom) == UB_ST_ENC_CP1250);
 e1_back();
 /* the same choices live: APPLIED installs and is remembered, REFUSED keeps the reading */
 CHECK(ub_text_choose_encoding(key, UB_ST_ENC_ISO8859_2, 0, 0, play_gen(), &t) == 0);
 (void)ub_text_produce();
 CHECK(ub_text_choice_outcome(t) == UB_TEXT_CHOICE_APPLIED && text_encoding(&bom) == UB_ST_ENC_ISO8859_2 && ub_text_ctl.epoch != e0 &&
       ub_text_enc_stored(key, &stored) && stored == UB_ST_ENC_ISO8859_2);
 CHECK(ub_text_choose_encoding(key, UB_ST_ENC_UTF16LE, 0, 0, play_gen(), &t) == 0);
 (void)ub_text_produce();
 CHECK(ub_text_choice_outcome(t) == UB_TEXT_CHOICE_REFUSED && text_encoding(&bom) == UB_ST_ENC_ISO8859_2 &&
       ub_text_p.forced == UB_ST_ENC_ISO8859_2);   /* a refused reading is never the one in force */
 CHECK(ub_hook_close() == 0); run(10);
 memset(ub_text_enc_mem, 0, sizeof ub_text_enc_mem);
 media_ms = -1;
 cases++;
}
static void encoding_choice_test(void) {
 struct ub_enc_choice rc;
 struct ub_engine_now en;
 unsigned char key[32], other[32];
 uint32_t bom = 9, e0, t, t1, t2, seq, enc, conf, forced;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 unlink(UB_TEXT_ENC_CHOICE_FILE);
 memset(ub_text_enc_mem, 0, sizeof ub_text_enc_mem);
 CHECK(ub_hook_open("/mnt/usb/sub/pl1250.srt") == 0 && text_on());
 media_ms = 0; media_paused = 0; run(100);
 CHECK(text_encoding(&bom) == UB_ST_ENC_CP1250);
 /* the record: this session, the file's key, Auto, what detection read */
 CHECK(choice_read(&rc) && rc.session == ub_text_ctl.gen && !memcmp(rc.key, ub_text_ctl.key, 32) && !rc.chosen &&
       rc.count >= 1 && rc.cand[0].enc == UB_ST_ENC_CP1250 && !strcmp(rc.path, "/mnt/usb/sub/pl1250.srt") && !(rc.flags & UB_ENC_REMEMBERED));
 memcpy(key, rc.key, 32); seq = rc.seq;
 /* another file's key, an unknown encoding: refused at once */
 memcpy(other, key, 32); other[0] ^= 1;
 CHECK(ub_text_choose_encoding(other, UB_ST_ENC_CP1252, 0, 0, play_gen(), &t) == -1 && ub_text_choose_encoding(key, UB_ST_ENC_COUNT, 0, 0, play_gen(), &t) == -1);
 /* a choice: read again that way, a new epoch, the record and TEXT's control follow */
 e0 = ub_text_ctl.epoch;
 /* the offer's TEXT session is checked under the lock: an older session of the same file is refused */
 CHECK(ub_text_choose_encoding(key, UB_ST_ENC_ISO8859_2, 0, ub_text_ctl.gen + 1u, play_gen(), &t) == -1);
 CHECK(ub_text_choose_encoding(key, UB_ST_ENC_ISO8859_2, 0, ub_text_ctl.gen, play_gen(), &t) == 0 && ub_text_choice_outcome(t) == UB_TEXT_CHOICE_PENDING);
 CHECK(outcome_after(t, 50) == UB_TEXT_CHOICE_APPLIED);
 CHECK(text_encoding(&bom) == UB_ST_ENC_ISO8859_2 && ub_text_ctl.epoch != e0);
 CHECK(choice_read(&rc) && rc.seq > seq && rc.chosen == UB_ST_ENC_ISO8859_2 && !(rc.flags & UB_ENC_ASK));
 ub_text_encoding_now(&enc, &conf, &bom, &forced);
 CHECK(enc == UB_ST_ENC_ISO8859_2 && forced == UB_ST_ENC_ISO8859_2);
 /* a reading the file does not parse in: refused once, the old text and its encoding stay */
 {
  uint32_t cues = ub_text_ctl.cues, tries = text_log_count("re-read in encoding");
  CHECK(ub_text_choose_encoding(key, UB_ST_ENC_UTF16LE, 0, 0, play_gen(), &t) == 0 && outcome_after(t, 50) == UB_TEXT_CHOICE_REFUSED);
  run(200);
  ub_text_engine_now(&en);
  CHECK(text_log_count("re-read in encoding") == tries + 1 && text_encoding(&bom) == UB_ST_ENC_ISO8859_2 && ub_text_ctl.cues == cues &&
        en.ready && !en.failed && ub_text_ctl.chosen == UB_ST_ENC_ISO8859_2);
 }
 /* a newer request overtakes an older one */
 CHECK(ub_text_choose_encoding(key, UB_ST_ENC_CP1251, 0, 0, play_gen(), &t1) == 0 && ub_text_choose_encoding(key, UB_ST_ENC_CP1252, 0, 0, play_gen(), &t2) == 0);
 CHECK(ub_text_choice_outcome(t1) == UB_TEXT_CHOICE_GONE && outcome_after(t2, 50) == UB_TEXT_CHOICE_APPLIED && text_encoding(&bom) == UB_ST_ENC_CP1252);
 /* a stale request changes nothing: cancelled by the core during its
  * re-read, overtaken during it, or the file changed in place since it was asked */
 {
  uint32_t e1 = ub_text_ctl.epoch, cues = ub_text_ctl.cues, k, fi = 0;
  memcpy(hook_key, key, 32);
  CHECK(ub_text_choose_encoding(key, UB_ST_ENC_ISO8859_2, 0, 0, play_gen(), &hook_ticket) == 0);
  read_hook = cancel_hook;
  CHECK(outcome_after(hook_ticket, 50) == UB_TEXT_CHOICE_GONE && !read_hook);
  CHECK(text_encoding(&bom) == UB_ST_ENC_CP1252 && ub_text_ctl.epoch == e1 && ub_text_ctl.cues == cues && ub_text_ctl.chosen == UB_ST_ENC_CP1252);
  CHECK(ub_text_choose_encoding(key, UB_ST_ENC_ISO8859_2, 0, 0, play_gen(), &hook_ticket) == 0);
  ub_text_reparse_hook = overtake_hook;   /* after the first check: the final one must see it */
  e1 = ub_text_ctl.epoch;
  (void)ub_text_produce();                /* that re-read alone: it installs nothing */
  CHECK(!ub_text_reparse_hook && text_encoding(&bom) == UB_ST_ENC_CP1252 && ub_text_ctl.epoch == e1 && ub_text_ctl.chosen == UB_ST_ENC_CP1252);
  run(50);
  CHECK(ub_text_choice_outcome(hook_ticket) == UB_TEXT_CHOICE_GONE && outcome_after(hook_ticket2, 50) == UB_TEXT_CHOICE_APPLIED &&
        text_encoding(&bom) == UB_ST_ENC_CP1250);
  /* changed in place: the re-read finds other bytes, a new digest; gone, the old key and text stay */
  for (k = 0; k < nfiles; k++) if (!strcmp(files[k].path, "/mnt/usb/sub/pl1250.srt")) fi = k;
  {
   static const char changed[] = "1\n00:00:01,000 --> 00:00:03,000\nZmieniony plik \xBF\xF3\xB3w\n";
   const uint8_t *was = files[fi].data;
   size_t wn = files[fi].n;
   e1 = ub_text_ctl.epoch;
   CHECK(ub_text_choose_encoding(key, UB_ST_ENC_ISO8859_2, 0, 0, play_gen(), &t) == 0);
   files[fi].data = (const uint8_t *)changed; files[fi].n = sizeof changed - 1;
   CHECK(outcome_after(t, 50) == UB_TEXT_CHOICE_GONE);
   CHECK(!memcmp(ub_text_ctl.key, key, 32) && text_encoding(&bom) == UB_ST_ENC_CP1250 && ub_text_ctl.epoch == e1 && ub_text_ctl.chosen == UB_ST_ENC_CP1250);
   files[fi].data = was; files[fi].n = wn;
  }
 }
 /* through the controller: the offer it answers (ENC_OFFER: the record's session and seq) and the file's key */
 {
  struct ub_sub_req r; struct ub_sub_state st;
  ub_test_tick();   /* the controller took TEXT's record (its offer) */
  memset(&r, 0, sizeof r); r.seq = 900; r.epoch = bd.state.epoch; r.op = UB_SUB_SET_ENCODING;
  r.enc.text_session = bd.enc_rec.session; r.enc.record_seq = bd.enc_rec.seq; CHECK(bd.enc_rec.session == ub_text_ctl.gen);
  memcpy(r.enc.key, key, 32); r.enc.enc = UB_ST_ENC_CP1250;
  CHECK(ub_test_process(&r, &st) == UB_OK && !ub_receipt_find(&st, 900)); run(50); ub_test_refresh(&st);
  CHECK(UB_STATUS_ENC(st.text_encoding) == UB_ST_ENC_CP1250 && UB_STATUS_ENC_FORCED(st.text_encoding) == UB_ST_ENC_CP1250);
  {   /* the receipt once TEXT read the file that way, and TEXT's session in the status */
   const struct ub_sub_receipt *rc; ub_test_tick(); ub_test_refresh(&st); rc = ub_receipt_find(&st, 900);
   CHECK(rc && rc->outcome == UB_BUS_O_APPLIED && rc->value == (int32_t)UB_ST_ENC_CP1250 && st.text_session == ub_text_ctl.gen);
  }
  ub_test_tick(); r.enc.text_session = bd.enc_rec.session; r.enc.record_seq = bd.enc_rec.seq;   /* the record republished after the choice */
  r.seq = 901; r.enc.key[0] ^= 1; CHECK(ub_test_process(&r, &st) == UB_STALE);
  r.seq = 902; r.enc.key[0] ^= 1; r.enc.enc = UB_ST_ENC_COUNT; CHECK(ub_test_process(&r, &st) == UB_BAD_PATH);
  r.seq = 903; r.enc.enc = UB_ST_ENC_CP1250; r.enc.record_seq--; CHECK(ub_test_process(&r, &st) == UB_STALE);   /* an older record */
 }
 /* "Not now": Auto at once, no re-read, the question answered */
 {
  uint32_t parsed = text_log_count("parsed /mnt/usb/sub/pl1250.srt");
  CHECK(ub_text_choose_encoding(key, 0, UB_ENC_SET_ASKED, 0, play_gen(), &t) == 0 && ub_text_choice_outcome(t) == UB_TEXT_CHOICE_APPLIED);
  run(50);
  CHECK(text_log_count("parsed /mnt/usb/sub/pl1250.srt") == parsed && choice_read(&rc) && !rc.chosen && !(rc.flags & UB_ENC_ASK) && ub_text_ctl.answered);
 }
 /* the file's choice comes back when it is opened again (this process's memory) */
 CHECK(ub_text_choose_encoding(key, UB_ST_ENC_ISO8859_2, 0, 0, play_gen(), &t) == 0 && outcome_after(t, 50) == UB_TEXT_CHOICE_APPLIED);
 CHECK(ub_hook_close() == 0); run(10);
 CHECK(ub_hook_open("/mnt/usb/sub/pl1250.srt") == 0); run(100);
 CHECK(text_encoding(&bom) == UB_ST_ENC_ISO8859_2 && choice_read(&rc) && rc.chosen == UB_ST_ENC_ISO8859_2 && (rc.flags & UB_ENC_REMEMBERED) &&
       rc.session == ub_text_ctl.gen);
 CHECK(ub_hook_close() == 0); run(10);
 /* ... and from the stick's entry the controller found for the key (STORE_GET): handed with
  * the start (enc_preset), taken by that session only and only for that very key; none stored: detection */
 {
  unsigned char other[32];
  memcpy(other, key, 32); other[0] ^= 1;
  memset(ub_text_enc_mem, 0, sizeof ub_text_enc_mem);
  ub_text_enc_preset(key, 1, UB_ST_ENC_CP1252);
  CHECK(ub_text_start_ms("/mnt/usb/sub/pl1250.srt", UB_TEXT_OWN, 255, 0, 0) == 0); run(100);
  CHECK(text_encoding(&bom) == UB_ST_ENC_CP1252 && choice_read(&rc) && rc.chosen == UB_ST_ENC_CP1252 && (rc.flags & UB_ENC_REMEMBERED));
  ub_text_stop("test"); run(10);
  CHECK(ub_text_start_ms("/mnt/usb/sub/pl1250.srt", UB_TEXT_OWN, 255, 0, 0) == 0); run(100);   /* one start takes it */
  CHECK(text_encoding(&bom) == UB_ST_ENC_CP1250 && choice_read(&rc) && !rc.chosen && !(rc.flags & UB_ENC_REMEMBERED));
  ub_text_stop("test"); run(10);
  ub_text_enc_preset(other, 1, UB_ST_ENC_CP1252);                                              /* the file changed since its probe */
  CHECK(ub_text_start_ms("/mnt/usb/sub/pl1250.srt", UB_TEXT_OWN, 255, 0, 0) == 0); run(100);
  CHECK(text_encoding(&bom) == UB_ST_ENC_CP1250 && choice_read(&rc) && !rc.chosen && !(rc.flags & UB_ENC_REMEMBERED));
  ub_text_stop("test"); run(10);
  ub_text_enc_preset(key, 0, 0);                                                               /* none stored */
  CHECK(ub_text_start_ms("/mnt/usb/sub/pl1250.srt", UB_TEXT_OWN, 255, 0, 0) == 0); run(100);
  CHECK(text_encoding(&bom) == UB_ST_ENC_CP1250 && choice_read(&rc) && !rc.chosen && !(rc.flags & UB_ENC_REMEMBERED));
  ub_text_stop("test"); run(10);
  /* the io thread's key is TEXT's own (one hash): file_key of the file equals the record's key */
  {unsigned char k2[32]; CHECK(ub_text_file_key("/mnt/usb/sub/pl1250.srt", k2) == 0 && !memcmp(k2, key, 32));
   CHECK(ub_text_file_key("/mnt/usb/sub/no-such.srt", k2) == -1);}
 }
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0); run(100);
 CHECK(choice_read(&rc) && memcmp(rc.key, key, 32) && !rc.chosen && (rc.flags & UB_ENC_UNICODE) && text_encoding(&bom) == UB_ST_ENC_UTF8);
 /* a pending choice when another file comes: gone */
 memcpy(other, rc.key, 32);
 CHECK(ub_text_choose_encoding(other, UB_ST_ENC_CP1250, 0, 0, play_gen(), &t) == 0);
 CHECK(ub_hook_close() == 0); run(10);
 CHECK(ub_text_choice_outcome(t) == UB_TEXT_CHOICE_GONE);
 /* a file that does not parse in its stored reading: FAILED PARSE; a choice opens the same
  * session again, applied */
 {
  uint32_t g;
  ub_text_enc_remember(key, UB_ST_ENC_UTF16LE);
  CHECK(!ub_text_start_ms("/mnt/usb/sub/pl1250.srt", UB_TEXT_OWN, 255, 0, 0));
  run(50);
  ub_text_engine_now(&en);
  CHECK(en.failed && en.fail_code == UB_ENGINE_FAIL_PARSE && !en.ready && choice_read(&rc) && rc.session == en.session);
  g = en.session;
  run(100);
  CHECK(text_log_count("started again") == 0);
  CHECK(ub_text_choose_encoding(key, 0, 0, 0, play_gen(), &t) == 0 && outcome_after(t, 50) == UB_TEXT_CHOICE_APPLIED);
  ub_text_engine_now(&en);
  CHECK(en.session == g && en.ready && !en.failed && en.cues == 1 && text_log_count("started again") == 1 && text_encoding(&bom) == UB_ST_ENC_CP1250);
  ub_text_stop("test"); run(10);
 }
 /* the question (the library's rule): asked with both readings and the line; answered, it
  * is gone and the file is not asked again */
 memset(ub_text_enc_mem, 0, sizeof ub_text_enc_mem);
 CHECK(ub_hook_open("/mnt/usb/sub/ask.srt") == 0); run(100);
 CHECK(choice_read(&rc) && (rc.flags & UB_ENC_ASK) && rc.asked == 2 && rc.cand[0].enc == UB_ST_ENC_CP1250 && rc.cand[1].enc == UB_ST_ENC_CP1252 &&
       !strcmp(rc.cand[1].sample, "Les caract\xC3\xA8res sp\xC3\xA9" "ciaux du r\xC3\xA9pertoire.") && rc.sample_line == 3 && rc.confidence == 0);
 memcpy(key, rc.key, 32);
 CHECK(ub_text_choose_encoding(key, UB_ST_ENC_CP1252, UB_ENC_SET_ASKED, 0, play_gen(), &t) == 0 && outcome_after(t, 50) == UB_TEXT_CHOICE_APPLIED);
 CHECK(choice_read(&rc) && !(rc.flags & UB_ENC_ASK) && rc.chosen == UB_ST_ENC_CP1252 && rc.asked == 2 && text_encoding(&bom) == UB_ST_ENC_CP1252);
 CHECK(ub_hook_close() == 0); run(10);
 CHECK(ub_hook_open("/mnt/usb/sub/ask.srt") == 0); run(100);
 CHECK(choice_read(&rc) && !(rc.flags & UB_ENC_ASK) && (rc.flags & UB_ENC_REMEMBERED) && rc.chosen == UB_ST_ENC_CP1252);
 CHECK(ub_hook_close() == 0); run(10);
 memset(ub_text_enc_mem, 0, sizeof ub_text_enc_mem);
 media_ms = -1;
 cases++;
}
static void cjk_test(void) {
 struct ub_st_stats st;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/cjk.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0; run(1300);
 CHECK(ub_text_cjk_map && ub_text_cjk_bytes > (2u << 20));
 CHECK(!text_log_has("CJK fallback"));                  /* mapped and registered for both backends it has */
 CHECK(nonzero(screen) > 3000);
 memset(&st, 0, sizeof st); st.size = sizeof st;
 CHECK(!ub_text_lib.api->engine_stats(ub_text_lib.e, &st) && st.heap_used < (16u << 20));
 CHECK(ub_hook_close() == 0);
 run(10);
 media_ms = -1;
 cases++;
}
static void empty_srt_test(void) {
 struct ub_engine_now en;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/none.srt") == 0 && text_on());
 media_ms = 0; media_paused = 0; run(300);
 ub_text_engine_now(&en);
 CHECK(en.active && !ub_text_ctl.cues && !en.line_ready);
 CHECK(ub_hook_close() == 0);
 media_ms = -1;
 cases++;
}
/* The readiness receipt (sub_sync.h struct ub_engine_now: ready, cues,
 * fail_code), per session, through TEXT's own start (no controller): a file
 * with cues, a valid file without any, text that is not subtitles, a file over
 * 4 MiB, an unreadable one, a window that cannot be opened (ready stays), and
 * a new session that clears the old one's receipt. */
static void ready_now(struct ub_engine_now *en) { memset(en, 0x5a, sizeof *en); ub_text_engine_now(en); }
static void readiness_test(void) {
 struct ub_engine_now en;
 uint32_t g;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(!ub_text_start_ms("/mnt/usb/sub/sub.srt", UB_TEXT_OWN, 255, 0, 0));
 ready_now(&en);   /* asked, not read yet: neither ready nor failed */
 CHECK(en.active && !en.ready && !en.cues && !en.failed && en.fail_code == UB_ENGINE_FAIL_NONE);
 media_ms = 0; run(50);
 ready_now(&en);   /* display Off: ready all the same */
 CHECK(en.ready && en.cues == 4 && en.line_ready && !en.failed && en.fail_code == UB_ENGINE_FAIL_NONE && en.session == ub_text_ctl.gen);
 g = en.session;
 /* a valid file without subtitles: ready, 0 cues, no line */
 CHECK(!ub_text_start_ms("/mnt/usb/sub/none.srt", UB_TEXT_OWN, 255, 0, 0));
 ready_now(&en);
 CHECK(en.session != g && !en.ready && !en.cues && !en.failed);   /* the old session's receipt is not this one's */
 run(50);
 ready_now(&en);
 CHECK(en.ready && !en.cues && !en.line_ready && !en.failed && en.fail_code == UB_ENGINE_FAIL_NONE);
 /* text with no timing line: not subtitles */
 CHECK(!ub_text_start_ms("/mnt/usb/sub/prose.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(!en.ready && !en.cues && en.failed && en.fail_code == UB_ENGINE_FAIL_PARSE && strstr(ub_text_ctl.reason, "not a subtitle file"));
 /* a zero-byte file through the controller: accepted, a valid file without subtitles */
 CHECK(ub_text_probe("/mnt/usb/sub/zero.srt") == 0);
 CHECK(!ub_text_start_ms("/mnt/usb/sub/zero.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(en.ready && !en.cues && !en.failed);
 /* bytes of a BOM that is not a leading BOM are text, not blanks */
 CHECK(!ub_text_start_ms("/mnt/usb/sub/bomjunk.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(!en.ready && en.failed && en.fail_code == UB_ENGINE_FAIL_PARSE);
 /* a UTF-16 BOM and line ends only: blank */
 CHECK(!ub_text_start_ms("/mnt/usb/sub/blank16.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(en.ready && !en.cues && !en.failed);
 /* timing lines whose cues are all empty: a valid file, nothing to show */
 CHECK(!ub_text_start_ms("/mnt/usb/sub/blank_cues.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(en.ready && !en.cues && !en.failed);
 /* over 4 MiB */
 CHECK(!ub_text_start_ms("/mnt/usb/sub/big.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(!en.ready && en.failed && en.fail_code == UB_ENGINE_FAIL_SIZE);
 /* not on the stick */
 CHECK(!ub_text_start_ms("/mnt/usb/sub/gone.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(!en.ready && en.failed && en.fail_code == UB_ENGINE_FAIL_FILE);
 /* the window cannot be opened (the presenter's, T3): the file was accepted (ready); the controller counts
  * the window as the session's failure (its one silent retry: failure_test) */
 x_open_fail = 1;
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on() && ub_hook_set_display(0) == 0);
 seek_to(1100); run(100);
 ready_now(&en);
 {
  uint32_t e, g;
  int f;
  engine_now_of(&e, &g, &f);
  CHECK(!x_open_fail && en.ready && en.cues == 4 && !en.failed && pres_window_failed() && f && e == UB_RECOVER_TEXT && g == en.session);
  CHECK(ops_health().attach == UB_PA_WINDOW_FAILED && !WIN_UP());
 }
 CHECK(hook_close() == 0);
 /* stopped: nothing is wanted, no receipt */
 ub_text_stop("test");
 ready_now(&en);
 CHECK(!en.active && !en.ready && !en.cues && !en.failed && en.fail_code == UB_ENGINE_FAIL_NONE);
 run(20);
 media_ms = -1;
 cases++;
}
/* One engine: a TEXT session that fails for good
 * is reopened silently once, keeping D and the display; the retry's own failure is
 * the recovery state, never ESL. Typed failures reach ub_engine_now (a file over 4 MiB, a
 * library whose hash does not match); a file UFS cannot read is no session: the Open
 * answers 3, as stock does without a file. */
static void failure_test(void) {
 uint32_t g1, g2;
 struct ub_engine_now n;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 ub_text_lib.failures = 0;
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; run(50); g1 = ub_text_ctl.gen;
 text_fail_window();
 ub_test_tick(); run(50); g2 = ub_text_ctl.gen;
 CHECK(text_on() && g2 != g1 && !bd.state.recover_engine && own_display_on());   /* retried once */
 text_fail_window(); ub_test_tick();                                                 /* the retry fails too */
 CHECK(bd.state.recover_engine == UB_RECOVER_TEXT && bd.state.recover_session == g2 && ub_text_ctl.gen == g2);
 ub_test_tick(); CHECK(ub_text_ctl.gen == g2);                                       /* no second retry */
 CHECK(ub_hook_session_end(0) == 0 && !text_on());
 /* a file over 4 MiB: refused with its code */
 CHECK(ub_hook_open("/mnt/usb/sub/big.srt") == 0 && text_on()); run(50);
 ub_text_engine_now(&n); CHECK(n.failed && n.fail_code == UB_ENGINE_FAIL_SIZE && !n.ready);
 CHECK(ub_hook_session_end(0) == 0);
 /* a file UFS cannot read: no session */
 loaded_value = 0;   /* as stock has it at an Open (F4) */
 CHECK(ub_hook_open("/mnt/usb/sub/gone.srt") == 3 && !eng_now() && !loaded_value);
 CHECK(ub_hook_session_end(0) == 0);
 /* a library whose hash does not match: LIBRARY */
 unload_engine(); handoff(UB_TEXT_OWN, 0);
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on()); run(50);
 ub_text_engine_now(&n); CHECK(n.failed && n.fail_code == UB_ENGINE_FAIL_LIBRARY);
 CHECK(ub_hook_session_end(0) == 0);
 unload_engine(); handoff(UB_TEXT_OWN, 1);
 media_ms = -1;
 cases++;
}
/* ------------------------------------------- the cases the source operations enable */
/* every READY or SHOWN slot is of this epoch */
static int slots_of_epoch_only(uint32_t epoch) {
 unsigned i;
 for (i = 0; i < UB_TS_SLOTS; i++) {
  uint32_t st = ub_ts_state(&ub_text_q.slot[i]);
  if ((st == UB_TS_READY || st == UB_TS_SHOWN) && ub_text_q.slot[i].epoch != epoch) return 0;
 }
 return 1;
}
/* every slot FREE, but the ones a preparation holds (BUSY) */
static int all_free_but_busy(void) {
 unsigned i;
 for (i = 0; i < UB_TS_SLOTS; i++) {
  uint32_t st = ub_ts_state(&ub_text_q.slot[i]);
  if (st != UB_TS_FREE && st != UB_TS_BUSY) return 0;
 }
 return 1;
}
/* the slots a retired engine session left after its END, or -1: only READY ones of that session may be left
 * (published between the presenter's release() and the retirement; the next binding frees them),
 * never a SHOWN one, a BUSY one or another session's */
static int slots_left_of(uint32_t session) {
 unsigned i;
 int n = 0;
 for (i = 0; i < UB_TS_SLOTS; i++) {
  uint32_t st = ub_ts_state(&ub_text_q.slot[i]);
  if (st == UB_TS_FREE) continue;
  if (st != UB_TS_READY || ub_text_q.slot[i].session != session) return -1;
  n++;
 }
 return n;
}
static uint32_t pr12_ready;                     /* bit per slot READY before the publication */
static void pr12_retire(void) {                 /* a Stop between a preparation's end and its publication */
 unsigned i;
 pr12_ready = 0;
 for (i = 0; i < UB_TS_SLOTS; i++) if (ub_ts_state(&ub_text_q.slot[i]) == UB_TS_READY) pr12_ready |= 1u << i;
 ub_text_stop("test: between a preparation and its publication");
}
/* the END's other order: ub_hook_close posts the END to the presenter and then wakes the
 * controller, which retires TEXT's session (own_stop), so on their two threads the presenter's release() can
 * come first; a slot finished in between is published READY, its epoch still current */
static void pr15_end_first(void) {
 ops_settle();                                  /* the END confirmed: release() ran, the window cleared */
 CHECK(all_free_but_busy());
}
/* cue 1 shows; cue 2's timed commit is drawn and waits for its send when Off and
 * On supersede the want: refused at the authorisation. Until cue 2's time what goes out is cue 1, chosen
 * again (its own slot and rectangles), never cue 2's pixels under cue 1's tag. */
static int rs_armed;
static int64_t rs_media = -1;
static void rs_wait(void *p, const struct ub_rect *w, unsigned n, int64_t frame) {
 if (rs_armed && media_ms >= 2300 && media_ms < 2500) {
  rs_armed = 0; rs_media = media_ms;
  CHECK(ub_hook_set_display(1) == 0 && ub_hook_set_display(0) == 0);   /* Off, On: two newer wants */
 }
 ops_wait_real(p, w, n, frame);
}
static void sol_r1_text_case(void) {
 uint32_t ab0;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on() && ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0; run(2000);                   /* cue 1 (1.0-2.5 s) up */
 reference(2000 * 90, 0, 255); CHECK(nonzero(ref) > 100 && !memcmp(screen, ref, 1920u * 1080u * 4u));
 ab0 = ops_health().abandoned;
 ops_wait_real = pres_drt.rt.wait_send; pres_drt.rt.wait_send = rs_wait; rs_armed = 1;
 while (rs_armed && media_ms < 2500) run(1);                  /* cue 2's commit, planned ahead of 2.5 s */
 run(2);
 pres_drt.rt.wait_send = ops_wait_real;
 CHECK(!rs_armed && rs_media >= 2300 && ops_health().abandoned == ab0 + 1);
 run(25);                                                      /* the lane's first sample read after On */
 if (media_ms < 2500) { reference(media_ms * 90, 0, 255); CHECK(!memcmp(screen, ref, 1920u * 1080u * 4u)); }   /* cue 1 again */
 run(300);                                                     /* then cue 2 at its time */
 reference(media_ms * 90, 0, 255); CHECK(!memcmp(screen, ref, 1920u * 1080u * 4u));
 CHECK(hook_close() == 0);
 media_ms = -1;
 cases++;
}
/* the room's picture needs no film clock: with no clock at all (nothing plays
 * yet) a preview opens, is drawn, and goes when the room's request ends */
static void sol_r1_room_case(void) {
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 room_off();
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on() && ub_hook_set_display(0) == 0);
 media_ms = -1; run(200);                                     /* no clock */
 room_picture(1, 1, 4);
 run(300);
 CHECK(mapped && ((const uint32_t *)(const void *)screen)[10] == 0xff000000u && ub_text_room.active);
 room_off();
 run(300);
 CHECK(!ub_text_room.active && nonzero(screen) == 0);
 CHECK(hook_close() == 0);
 cases++;
}

/* ---------------------------- the presenter cutover's seams */
/* with no film clock at all, the room ends (its end is committed: cleared); and
 * with the viewer's Off and no clock, a new room's picture is shown and its end goes back to hidden */
static void sol5_no_clock_case(void) {
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1); room_off();
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on() && ub_hook_set_display(0) == 0);
 media_ms = -1; run(200);                                     /* no clock */
 room_picture(1, 1, 4);
 run(300);
 CHECK(mapped && ((const uint32_t *)(const void *)screen)[10] == 0xff000000u && ub_text_room.active);
 room_off(); run(300);                                        /* the room ended, still no clock */
 CHECK(!ub_text_room.active && nonzero(screen) == 0);
 cases++;
 CHECK(ub_hook_set_display(1) == 0); run(50);                 /* Off */
 CHECK(!mapped && ops_health().vis == UB_PV_VIEWER_HIDDEN);
 room_picture(2, 1, 4);
 run(300);
 CHECK(mapped && ((const uint32_t *)(const void *)screen)[10] == 0xff000000u && ub_text_room.active);   /* shown while Off */
 room_off(); run(300);
 CHECK(!ub_text_room.active && nonzero(screen) == 0 && !mapped && ops_health().vis == UB_PV_VIEWER_HIDDEN);
 room_off();
 CHECK(hook_close() == 0);
 cases++;
}
/* m1 and m2: a preview commit refused at its authorisation. The planned-send wait of the next preview
 * commit asks the same display intent again (a newer want) and, for m1, has the room move its look on
 * (a newer picture the producer has not made yet). */
static unsigned m_begins;
static struct ub_present_ops m_ops;
static int m_begin(void *p, const struct ub_rect *d, unsigned n, struct ub_surface *s) { m_begins++; return ub_drt_begin(p, d, n, s); }
static int m_armed, m_on;
static uint32_t m_next_owner;
static void m_wait(void *p, const struct ub_rect *w, unsigned n, int64_t frame) {
 if (m_armed && ub_text_src.commit_pv >= 0) {
  m_armed = 0;
  CHECK(ub_hook_set_display(m_on ? 0u : 1u) == 0);                 /* refused: a newer want */
  if (m_next_owner) room_picture(m_next_owner, 3, 4);             /* the look moved on meanwhile */
 }
 ops_wait_real(p, w, n, frame);
}
static void m_install(int on, uint32_t next) {
 m_on = on; m_next_owner = next; m_armed = 1;
 ops_wait_real = pres_drt.rt.wait_send; pres_drt.rt.wait_send = m_wait;
 m_ops = *pres_drt.rt.ops; m_ops.begin = m_begin; pres_drt.rt.ops = &m_ops; m_begins = 0;
}
static void m_uninstall(void) { pres_drt.rt.wait_send = ops_wait_real; pres_drt.rt.ops = &ub_drt_ops; }
/* the producer and the presenter in turn until the armed commit was refused */
static void m_until_refused(void) {
 unsigned i;
 for (i = 0; i < 2000 && m_armed; i++) { (void)ub_text_produce(); (void)ub_pres_step(); sim_ms++; }
 CHECK(!m_armed);
}
/* m1: after the refused commit the room's wanted picture is not made yet: the presenter waits for it (its
 * publication wakes it) instead of committing at once again a frame the source cannot draw, each time
 * writing the buffer anew (up to 8 MB per pass for a plate) */
static void m1_case(void) {
 unsigned i, ab0;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1); room_off();
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on() && ub_hook_set_display(0) == 0);
 media_ms = 200; media_paused = 0; run(200);                    /* the film plays, before its first cue */
 room_picture(1, 1, 4); run(300);
 CHECK(mapped && ((const uint32_t *)(const void *)screen)[10] == 0xff000000u && ub_text_room.shown.seq == 1);
 ab0 = ops_health().abandoned;
 m_install(1, 1);
 room_picture(1, 2, 5);
 m_until_refused();
 CHECK(ops_health().abandoned == ab0 + 1);
 m_begins = 0;
 for (i = 0; i < 20; i++) CHECK(ub_pres_step() > 0);           /* the producer has not made picture 3 yet */
 CHECK(m_begins == 0);                                         /* nothing written into the buffer meanwhile */
 CHECK(ops_health().abandoned == ab0 + 1 && mapped && ub_text_room.shown.seq == 1);
 m_uninstall();
 run(100);                                                    /* made and published: shown */
 CHECK(ub_text_room.shown.seq == 3 && mapped);
 room_off(); run(300);
 CHECK(!ub_text_room.active);
 CHECK(hook_close() == 0);
 media_ms = -1;
 cases++;
}
/* m2: the viewer's Off refuses the next preview commit while the room's picture shows: the picture stays
 * mapped (the room's exception) until the refused one goes out, never unmapped for one step */
static void m2_case(void) {
 unsigned i, u0;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1); room_off();
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on() && ub_hook_set_display(0) == 0);
 media_ms = -1; run(200);                                     /* no clock */
 room_picture(1, 1, 4); run(300);
 CHECK(mapped && ub_text_room.shown.seq == 1);
 m_install(0, 0);                                             /* Off arrives in the wait: it refuses the commit */
 room_picture(1, 2, 6);
 m_until_refused();
 u0 = unmap_calls;
 for (i = 0; i < 200 && ub_text_room.shown.seq != 2; i++) { (void)ub_text_produce(); (void)ub_pres_step(); CHECK(mapped && unmap_calls == u0); sim_ms++; }
 CHECK(ub_text_room.shown.seq == 2 && ((const uint32_t *)(const void *)screen)[300u * 1920u + 960u] == 0xffffffffu);   /* the white plate */
 m_uninstall();
 room_off(); run(300);                                        /* the room ends: hidden (the viewer's Off) */
 CHECK(!ub_text_room.active && !mapped && nonzero(screen) == 0 && ops_health().vis == UB_PV_VIEWER_HIDDEN);
 room_off();
 CHECK(hook_close() == 0);
 cases++;
}
/* 6g: the room ends (ROOM_STOP, or its session gone) while a picture's commit waits for its send: the picture lands
 * (a refusal at the authorisation would keep it in the window as pending damage, sent with the next
 * commit), but it is no longer the room's request: nothing is recorded for ROOM_SHOWN, and the next
 * prepare clears */
static int s_armed;
static void s_wait(void *p, const struct ub_rect *w, unsigned n, int64_t frame) {
 if (s_armed && ub_text_src.commit_pv >= 0) { s_armed = 0; room_off(); }
 ops_wait_real(p, w, n, frame);
}
static void stop_in_wait_case(void) {
 unsigned i;
 struct ub_text_room_shown sh;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on() && ub_hook_set_display(0) == 0);
 media_ms = -1; run(200);                                     /* no clock */
 room_picture(1, 1, 4); run(300);
 sh = room_shown();
 CHECK(sh.owner == 1 && sh.seq == 1 && ub_text_room.active);
 ops_wait_real = pres_drt.rt.wait_send; pres_drt.rt.wait_send = s_wait; s_armed = 1;
 room_picture(1, 2, 6);
 for (i = 0; i < 2000 && s_armed; i++) { (void)ub_text_produce(); (void)ub_pres_step(); sim_ms++; }
 CHECK(!s_armed);
 run(300);
 pres_drt.rt.wait_send = ops_wait_real;
 CHECK(room_shown().count == sh.count && !ub_text_room.active && nonzero(screen) == 0);
 CHECK(hook_close() == 0);
 cases++;
}
/* m6: with the presenter's "no clock" (INT64_MIN) and TEXT's own clock valid, as while an old binding is
 * attached during an Open's probe, prepare() answers nothing of the film (and never computes on INT64_MIN:
 * with D < 0 that overflowed, which UBSan stops) */
static void m6_case(void) {
 struct ub_rect d[UB_MAX_RECTS];
 unsigned n = 7;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1); room_off();
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on() && ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0; run(1400);
 ub_test_ctl_lock(); (void)sync_set(-2000); ub_test_ctl_unlock(); run(200);  /* D < 0; the presenter caught up */
 CHECK(ub_text_src.session == ub_text_ctl.gen && ub_text_ctl.sync_ms == -2000);
 CHECK(ub_text_src_prepare(0, INT64_MIN, d, &n) == -1 && n == 0 && ub_text_src.commit_tag == -1);
 CHECK(hook_close() == 0);
 media_ms = -1;
 cases++;
}
/* (display and binding transitions under the settings lock) and m7 (a reload binds with the display
 * intent of then): the viewer's toggle (Set_DisplayMode inside the popup's External row) from the player's
 * thread at exact points of Helper's switch and of its display command */
static int popup_on;
static int popup_original(int how) { (void)how; return ub_hook_set_display(popup_on ? 0u : 1u); }
static void popup_toggle(int on) { popup_on = on; ub_original_srt_toggle = popup_original; CHECK(!ub_hook_srt_toggle(1)); }
static void viewer_off(void) { popup_toggle(0); }
static struct worker sd_p;
static int sd_armed, sd_waited, sd_rc;
static void sd_seam(int where) {
 if (where != 12 || !sd_armed) return;                         /* Helper's display command, inside its display write */
 sd_armed = 0;
 memset(&sd_p, 0, sizeof sd_p); sd_p.fn = viewer_off;
 CHECK(!pthread_create(&sd_p.t, 0, worker_main, &sd_p));
 sd_waited = !worker_ended_within(&sd_p, 200);                 /* a post: it never waits */
}
static void display_on_fn(void) { ub_test_ctl_lock(); sd_rc = display_set(1); ub_test_ctl_unlock(); }
static int hidden_now(void) { return ops_health().vis == UB_PV_VIEWER_HIDDEN && !mapped && nonzero(screen) == 0 && !atomic_read(&bd.pres_shown); }
static void seam_display_case(void) {
 struct worker p, h;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
 popup_toggle(1);
 media_ms = 0; media_paused = 0; run(1200);                     /* cue 1 (1.0-2.5 s) up; each part below within it */
 CHECK(nonzero(screen) > 0 && mapped);
 /* A (a seam test): Helper's RELOAD held inside its switch; the viewer's Off is posted (it
  * never waits) and the controller applies it after the switch, on the new binding: hidden */
 gate2_reset(&g_switch); memset(&p, 0, sizeof p); memset(&h, 0, sizeof h);
 ub_test_switch_seam = switch_seam;
 h.fn = text_select_fn; p.fn = viewer_off;
 CHECK(!pthread_create(&h.t, 0, worker_main, &h));
 gate2_wait_at(&g_switch);
 ub_test_switch_seam = 0;
 CHECK(!pthread_create(&p.t, 0, worker_main, &p));
 CHECK(worker_ended_within(&p, 200) && !hidden_now());         /* posted, not applied inside the switch */
 gate2_release(&g_switch);
 pthread_join(h.t, 0); pthread_join(p.t, 0);
 CHECK(switch_rc == UB_OK && text_on() && ops_health().bind_id != 0);
 run(100);
 CHECK(hidden_now() && ops_health().bind_id == bd.pres_bound);
 cases++;
 /* B: Helper's display command (On) inside its display write; the viewer's Off is posted meanwhile and
  * applied after it, so the intent the presenter was told and the presenter's register agree: hidden */
 popup_toggle(1); run(300); CHECK(nonzero(screen) > 0 && mapped);
 memset(&h, 0, sizeof h); h.fn = display_on_fn;
 sd_armed = 1; sd_waited = 0; ub_test_switch_seam = sd_seam;
 CHECK(!pthread_create(&h.t, 0, worker_main, &h));
 pthread_join(h.t, 0); pthread_join(sd_p.t, 0);
 ub_test_switch_seam = 0;
 CHECK(!sd_armed && !sd_waited && sd_rc == UB_OK);
 run(100);
 CHECK(hidden_now());
 cases++;
 /* C (m7): Helper's RELOAD while the viewer's Off comes during its unlocked probe: the new binding starts
  * hidden (it was shown with the intent read before the probe) */
 popup_toggle(1); run(300); CHECK(nonzero(screen) > 0 && mapped);
 read_hook = viewer_off;
 ub_test_ctl_lock(); switch_rc = scoped_select("/mnt/usb/sub/sub.srt", SEL_RELOAD); ub_test_ctl_unlock();
 CHECK(!read_hook && switch_rc == UB_OK && text_on());
 run(100);
 CHECK(hidden_now() && ops_health().bind_id == bd.pres_bound);
 CHECK(hook_close() == 0);
 ub_original_srt_toggle = 0;
 media_ms = -1;
 cases++;
}
/* A cue's end that came due while the subtitles
 * were hidden is applied before the first frame after they are shown again. With Helper the clock lane runs
 * only while subtitles are shown (backend.c subtitle_live): while hidden the one estimator (media_clock.h)
 * keeps the last lane sample (not fresh, not extrapolated) and, 1.5 s after it, takes the stock Draw hook's
 * whole seconds. The replay runs the clock as on the player: the lane while shown (its first answer 40 ms
 * after it is asked again, then every 20 ms), Draw's second while hidden (5 ms after it begins, none while
 * paused); cue 1 1.2-3.3 s, cue 2 6.5-8.7 s. Any send with pixels of ours between On and cue 2 is the
 * defect. */
static int rt_live, rt_watch, rt_stale;
static int64_t rt_draw_next;
static uint64_t rt_lane_next;
static void rt_on_update(void) { if (rt_watch && nonzero(screen) > 0) rt_stale++; }
static void rt_seek(int64_t ms, int paused) { media_ms = ms; media_paused = paused; rt_draw_next = (ms / 1000 + 1) * 1000; }
static void rt_run(uint64_t ms) {
 uint64_t end = sim_ms + ms;
 while (sim_ms < end) {
  uint64_t before = sim_ms;
  int live = subtitle_live();
  if (live && !rt_live) rt_lane_next = sim_ms + 40;         /* the lane asked again: its first answer */
  rt_live = live;
  if (live && sim_ms >= rt_lane_next) { clock_in((uint64_t)media_ms * 45u, sim_ms, !media_paused); rt_lane_next = sim_ms + 20; }
  if (!media_paused && media_ms >= rt_draw_next + 5) {      /* Draw's new second; taken only without the lane */
   if (!live) clock_coarse_in((uint64_t)rt_draw_next * 45u, sim_ms);
   rt_draw_next += 1000;
  }
  (void)ub_text_produce();
  present_step();
  if (sim_ms == before) sim_ms++;
  if (!media_paused) media_ms += (int64_t)(sim_ms - before);
 }
}
static void reshow_case(void) {
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/reshow.srt") == 0 && text_on());
 popup_toggle(1);
 rt_live = 0; rt_seek(0, 0);
 x_update_hook = rt_on_update;
 /* 1: the viewer's Off with cue 1 up; its end (3.3 s) comes due while hidden; the viewer's On at 3.991 s,
  * 691 ms after it, before Draw's second 4 */
 rt_run(1500);
 CHECK(nonzero(screen) > 0 && mapped);
 viewer_off(); rt_run((uint64_t)(3991 - media_ms));
 CHECK(!mapped && nonzero(screen) == 0 && !subtitle_live());
 rt_watch = 1; rt_stale = 0;
 popup_toggle(1);
 rt_run((uint64_t)(4900 - media_ms));
 CHECK(rt_stale == 0 && nonzero(screen) == 0);    /* cue 1 never sent again: its end was applied first */
 rt_watch = 0;
 rt_run((uint64_t)(7000 - media_ms));
 CHECK(nonzero(screen) > 0 && mapped); cases++;    /* cue 2 on time: the clock is the lane's again */
 /* 2: paused inside cue 1, the firmware's Off (as at STOP); the position moves while hidden and paused (no
  * Draw, no lane); the firmware's On: the lane's paused sample at 4.0 s comes 40 ms later */
 rt_seek(2000, 1); rt_run(300);
 CHECK(nonzero(screen) > 0 && mapped);
 CHECK(ub_hook_set_display(1) == 0); rt_run(100);
 CHECK(!mapped && nonzero(screen) == 0 && !subtitle_live());
 rt_seek(4000, 1); rt_run(300);
 rt_watch = 1; rt_stale = 0;
 CHECK(ub_hook_set_display(0) == 0 && subtitle_live());
 rt_run(400);
 CHECK(rt_stale == 0 && nonzero(screen) == 0); cases++;   /* the paused clock from before Off did not choose cue 1 */
 rt_watch = 0;
 rt_seek(4000, 0); rt_run(3000);
 CHECK(nonzero(screen) > 0 && mapped);
 x_update_hook = 0;
 CHECK(hook_close() == 0);
 ub_original_srt_toggle = 0;
 media_ms = -1;
 cases++;
}
static void ops_cases(void) {
 /* PR12: a slot finished for a session retired meanwhile goes FREE, never READY (the
  * publication under the engine's lock); the presenter's release frees what it held of that session; a
  * new session, and a restart in place (a switch inside the playback), draw only their own frames */
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0; run(1400);                     /* cue 1 (1.0-2.5 s) up */
 CHECK(nonzero(screen) > 0);
 {
  uint32_t e0 = ub_text_ctl.epoch, b0;
  unsigned i;
  ub_text_publish_hook = pr12_retire;
  for (i = 0; i < 3000 && ub_text_publish_hook; i++) run(1);  /* the next preparation (cue 2) */
  CHECK(!ub_text_publish_hook && ub_text_ctl.epoch != e0);
  for (i = 0; i < UB_TS_SLOTS; i++) CHECK((pr12_ready >> i & 1u) || ub_ts_state(&ub_text_q.slot[i]) != UB_TS_READY);
  ops_settle();                                               /* the END confirmed: cleared, released */
  CHECK(!WIN_UP() && nonzero(screen) == 0 && slots_of_epoch_only(ub_text_ctl.epoch) && !ub_text_src.session);
  CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
  CHECK(ub_hook_set_display(0) == 0);
  run(300);
  CHECK(nonzero(screen) > 0 && ub_text_src.session == ub_text_ctl.gen && ub_text_src.shown >= 0 &&
        ub_text_q.slot[ub_text_src.shown].epoch == ub_text_ctl.epoch && slots_of_epoch_only(ub_text_ctl.epoch));
  b0 = ops_health().bind_id;
  e0 = ub_text_ctl.epoch;
  CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on() && ub_text_ctl.epoch != e0);   /* again, while it shows */
  CHECK(ub_hook_set_display(0) == 0);
  run(300);
  CHECK(ops_health().bind_id != b0 && WIN_UP() && nonzero(screen) > 0 && ub_text_src.session == ub_text_ctl.gen &&
        ub_text_q.slot[ub_text_src.shown].epoch == ub_text_ctl.epoch && slots_of_epoch_only(ub_text_ctl.epoch));
  CHECK(hook_close() == 0);
 }
 cases++;
 /* PR15b, the END's release() before the retirement: a slot finished between them is
  * published READY for the retired session; nothing draws it (no binding), it is the only slot held, and the
  * next binding frees it (the interleaving PR15's real threads reach under load) */
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0; run(1400);                     /* cue 1 (1.0-2.5 s) up */
 CHECK(nonzero(screen) > 0);
 {
  uint32_t e0 = ub_text_ctl.epoch, g0 = ub_text_ctl.gen;
  unsigned i;
  ub_text_publish_hook = pr15_end_first;
  for (i = 0; i < 3000 && ub_text_publish_hook; i++) run(1);  /* the next preparation (cue 2) */
  CHECK(!ub_text_publish_hook && ub_text_ctl.epoch == e0 && !WIN_UP() && nonzero(screen) == 0);
  CHECK(slots_left_of(g0) == 1);                              /* published after the release, its epoch current */
  CHECK(hook_close() == 0);                                   /* the retirement: TEXT stops */
  CHECK(ub_text_ctl.epoch != e0 && ub_text_ctl.gen != g0 && slots_left_of(g0) == 1);
  run(300);                                                   /* held by no binding, never drawn */
  CHECK(!WIN_UP() && nonzero(screen) == 0 && slots_left_of(g0) == 1);
  CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
  CHECK(ub_hook_set_display(0) == 0);
  run(300);                                                   /* the next binding: its own frames only */
  CHECK(nonzero(screen) > 0 && ub_text_src.session == ub_text_ctl.gen && ub_text_src.shown >= 0 &&
        ub_text_q.slot[ub_text_src.shown].epoch == ub_text_ctl.epoch && slots_of_epoch_only(ub_text_ctl.epoch));
  for (i = 0; i < UB_TS_SLOTS; i++) CHECK(ub_ts_state(&ub_text_q.slot[i]) == UB_TS_FREE || ub_text_q.slot[i].session != g0);
  CHECK(hook_close() == 0);
 }
 cases++;
 /* V6: the room's picture is shown while the viewer has subtitles Off; when the room
  * closes the window goes back to VIEWER_HIDDEN (cleared, unmapped); On brings the film's cue */
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 room_off();
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
 CHECK(ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0; run(1400);
 CHECK(nonzero(screen) > 0);
 CHECK(ub_hook_set_display(1) == 0); run(50);                   /* Off */
 CHECK(nonzero(screen) == 0 && !mapped && ops_health().vis == UB_PV_VIEWER_HIDDEN);
 {
  room_picture(1, 1, 4);
  run(300);
  CHECK(mapped && ((const uint32_t *)(const void *)screen)[10] == 0xff000000u && ub_text_room.active);   /* the black plate, while Off */
  room_off();
  run(300);
  CHECK(!ub_text_room.active && nonzero(screen) == 0 && !mapped && ops_health().vis == UB_PV_VIEWER_HIDDEN);
  CHECK(ub_hook_set_display(0) == 0); run(100);                  /* On: the film's cue at once */
  CHECK(nonzero(screen) > 0 && mapped && ops_health().vis == UB_PV_SHOWING);
 }
 CHECK(hook_close() == 0);
 media_ms = -1;
 cases++;
}

/* PR15: TEXT's slots at close and reuse with the producer and the presenter on their own
 * threads (the engine's producer loop; present.c's thread), the clock fed in real time by this thread
 * (which also wakes the presenter, as the clock thread and the producer will at the cutover):
 * a session started, bound, shown, ended while commits may be in flight (END confirmed through the
 * waiter), started again, PR15_CYCLES times. After every END no slot is SHOWN or BUSY and none of an
 * earlier session is held; the retired session's are FREE (release() frees its later epochs too) but a slot
 * published READY between the END's release() and the retirement (PR15b), which the next binding frees; ASan
 * sees no use of slot memory after the producer freed it, and ThreadSanitizer (subtitle_text_tsan_test) no
 * data race between the
 * producer, the presenter and the controller. Runs last: both threads stay. Nothing rests on the host's
 * speed: the first cycle plays until a cue is committed, and an END the hook's budget missed is waited for.
 * PR15_CYCLES: 200 in the ASan build; run_tests.py's ThreadSanitizer build runs 1000, 200 with --quick. */
#ifndef PR15_CYCLES
#define PR15_CYCLES 200
#endif
static uint64_t real_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }
static void real_sleep(unsigned ms) { usleep(ms * 1000u); }
static void *pr15_producer(void *u) { (void)u; return ub_text_producer(0); }
static uint32_t ub_pres_health_end(void) { return ops_health().end_seq; }
static unsigned pr15_held;                     /* slots published between an END's release() and the retirement */
static void pr15_threads(void) {
 pthread_t prod;
 unsigned cycle, commits = 0;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 ub_pgs_now_hook = real_ms; ub_pgs_sleep_hook = real_sleep;    /* real time from here on, for every thread */
 ub_pres_test_inline(0); ub_pres_test_started(0);            /* the presenter's own thread from here on */
 CHECK(!ub_pres_start());
 CHECK(!pthread_create(&prod, 0, pr15_producer, 0));
 pthread_detach(prod);
 for (cycle = 0; cycle < PR15_CYCLES; cycle++) {
  uint64_t until, media0 = 1000 + (uint64_t)(cycle * 37u % 2900u), t0;
  uint32_t seq, end, epoch, epoch0, session;
  int i, left;
  CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && text_on());
  CHECK(ub_hook_set_display(0) == 0);
  for (i = 0; i < 5000 && ops_health().bind_id != bd.pres_bound; i++) usleep(1000);   /* the presenter bound it */
  CHECK(ops_health().bind_id == bd.pres_bound);
  t0 = real_ms(); until = t0 + 10 + cycle % 31;
  /* samples every 4 ms while it plays; the first cycle plays on until a cue is committed (5 s at most: a
   * hang), so "shown" never rests on the presenter beating a 10-40 ms window on a loaded host */
  while (real_ms() < until || (!cycle && !ops_health().commits && real_ms() < t0 + 5000)) {
   clock_in((media0 + (real_ms() - t0)) * 45u, real_ms(), 1);
   ub_pres_wake();                                             /* as the clock thread and the producer will */
   usleep(4000);
  }
  commits = ops_health().commits;
  seq = ub_pres_health_end();
  pthread_mutex_lock(&ub_text_ctl.lock); session = ub_text_ctl.gen; epoch0 = ub_text_ctl.epoch; pthread_mutex_unlock(&ub_text_ctl.lock);
  CHECK(ub_hook_close() == 0);                                  /* TEXT stops; the END, waited for in the hook */
  /* the hook waits UB_LIFE_QUIESCE_WAIT_MS (the player's budget) and then lets the firmware go on, its fault
   * set; a loaded host can pass that budget, and the presenter's late confirmation clears the fault */
  end = ops_health().end_seq;
  CHECK(seq != end && !ub_pres_wait(end, 5000));
  CHECK(ops_health().end_done_seq == ops_health().end_seq && !ops_health().fault_seq);
  pthread_mutex_lock(&ub_text_ctl.lock); epoch = ub_text_ctl.epoch; pthread_mutex_unlock(&ub_text_ctl.lock);
  CHECK(epoch != epoch0);                                       /* retired: the hook ran the controller */
  /* the END's release() and TEXT's retirement run on two threads in either order: a slot published between
   * them stays READY until the next binding frees it (PR15b). Nothing else is held: no slot SHOWN, none of an
   * earlier cycle's session (each binding freed the one before), and a preparation under way ends FREE */
  for (i = 0; i < 5000 && slots_left_of(session) < 0; i++) usleep(1000);
  left = slots_left_of(session);
  CHECK(left >= 0);
  pr15_held += (unsigned)left;
 }
 CHECK(commits > 0 && !ops_health().fault_seq);
 printf("subtitle_text_test pr15: %u starts, shows and ENDs with the producer and the presenter on their own threads: every END confirmed, nothing SHOWN or of an earlier session held after each, %u slots published between an END's release and the retirement, held until the next binding\n", (unsigned)PR15_CYCLES, pr15_held);
 cases++;
}

/* ------------------------------------------- files of 4 MiB (gate T25-T33, TXT-HOST-4MIB) */
/* Valid files up to the 4 MiB limit load, through TEXT's own entry with the engine the
 * player gets (24 MiB heap, the ROM fonts, the glyph cache): every cue of the file, no
 * ENOMEM, cold (a new session: the old file freed first) and warm (a re-read in another
 * encoding while the old cues are still held). Rule (fixed before measuring): READY with
 * exactly the generated cue count, the encoding read as expected, and after the load at
 * most BIG_HEAP_AFTER of the heap in use, so the slots' layouts and the cache keep 6 MiB;
 * the densest one is then drawn. Dense: two lines a cue (about 38 000 cues); sparse: six
 * (about 8 000); tiny: 190 000 cues of one short line, no number, no blank line.
 * BIG_HEAP_PEAK covers what this test reads: every cold load and the warm re-reads of the
 * 8-bit files. It does not cover re-reading the 190 000-cue file while its cues are held (an
 * encoding or Character Code change of that file during playback): that peaks at 16 636 KiB (about 16.25 MiB),
 * above the rule and within the 24 MiB heap with 7 MiB to
 * spare, and an ENOMEM there keeps the old text (the re-read is refused, nothing lost). */
#define BIG_SIZE (4u << 20)
#define BIG_HEAP_AFTER (18u << 20)
/* Added after the first measurement (13.4 MiB with the line-at-a-time reading, 19.3 MiB
 * with a decoded copy of the file): the heap's peak over every load, the warm re-reads
 * included, stays 8 MiB under the 24 MiB cap (a look's layouts in the slots). */
#define BIG_HEAP_PEAK (16u << 20)
enum { BL_CP1251, BL_KOI8R, BL_CP1253, BL_CP1256, BL_CP1250, BL_UTF8 };
static const char *const big_lines[][2] = {
 /* cp1251 (ru) */ {"\xcf\xf0\xe8\xe2\xe5\xf2, \xea\xe0\xea \xf3 \xf2\xe5\xe1\xff \xe4\xe5\xeb\xe0 \xf1\xe5\xe3\xee\xe4\xed\xff \xe2\xe5\xf7\xe5\xf0\xee\xec?", "\xcc\xfb \xe4\xee\xeb\xe6\xed\xfb \xe8\xe4\xf2\xe8 \xe4\xee\xec\xee\xe9, \xf3\xe6\xe5 \xee\xf7\xe5\xed\xfc \xef\xee\xe7\xe4\xed\xee."},
 /* koi8_r (ru) */ {"\xf0\xd2\xc9\xd7\xc5\xd4, \xcb\xc1\xcb \xd5 \xd4\xc5\xc2\xd1 \xc4\xc5\xcc\xc1 \xd3\xc5\xc7\xcf\xc4\xce\xd1 \xd7\xc5\xde\xc5\xd2\xcf\xcd?", "\xed\xd9 \xc4\xcf\xcc\xd6\xce\xd9 \xc9\xc4\xd4\xc9 \xc4\xcf\xcd\xcf\xca, \xd5\xd6\xc5 \xcf\xde\xc5\xce\xd8 \xd0\xcf\xda\xc4\xce\xcf."},
 /* cp1253 (el) */ {"\xca\xe1\xeb\xe7\xf3\xf0\xdd\xf1\xe1, \xf0\xfe\xf2 \xe5\xdf\xf3\xe1\xe9 \xf3\xde\xec\xe5\xf1\xe1 \xf4\xef \xe2\xf1\xdc\xe4\xf5;", "\xd0\xf1\xdd\xf0\xe5\xe9 \xed\xe1 \xf0\xdc\xec\xe5 \xf3\xf0\xdf\xf4\xe9, \xe5\xdf\xed\xe1\xe9 \xf0\xef\xeb\xfd \xe1\xf1\xe3\xdc."},
 /* cp1256 (ar) */ {"\xe3\xd1\xcd\xc8\xc7\xa1 \xdf\xed\xdd \xcd\xc7\xe1\xdf \xe5\xd0\xc7 \xc7\xe1\xe3\xd3\xc7\xc1\xbf", "\xed\xcc\xc8 \xc3\xe4 \xe4\xd0\xe5\xc8 \xc5\xe1\xec \xc7\xe1\xc8\xed\xca\xa1 \xc7\xe1\xe6\xde\xca \xe3\xca\xc3\xce\xd1 \xcc\xcf\xc7."},
 /* cp1250 (pl) */ {"Za\xbf\xf3\xb3\xe6 g\xea\x9cl\xb9 ja\x9f\xf1, prosz\xea pana.", "Ju\xbf p\xf3\x9fno, musimy wraca\xe6 do domu."},
 /* utf8 (pl) */ {"Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 g\xc4\x99\xc5\x9bl\xc4\x85 ja\xc5\xba\xc5\x84, prosz\xc4\x99 pana.", "Ju\xc5\xbc p\xc3\xb3\xc5\xbano, musimy wraca\xc4\x87 do domu."}};
/* bytes appended to out in the file's form: as they are, or UTF-8 as UTF-16 (1 LE, 2 BE; BMP only) */
static uint32_t big_put(uint8_t *out, uint32_t at, uint32_t cap, const char *s, uint32_t n, int utf16) {
 uint32_t i = 0, k = at;
 if (!utf16) { if (n > cap - at) return 0; memcpy(out + at, s, n); return n; }
 while (i < n) {
  uint32_t c = (uint8_t)s[i], len = c < 0x80 ? 1 : c < 0xE0 ? 2 : 3;
  CHECK(c < 0xF0 && i + len <= n);
  if (len == 2) c = (c & 0x1Fu) << 6 | ((uint8_t)s[i + 1] & 0x3Fu);
  else if (len == 3) c = (c & 0x0Fu) << 12 | ((uint8_t)s[i + 1] & 0x3Fu) << 6 | ((uint8_t)s[i + 2] & 0x3Fu);
  if (k + 2 > cap) return 0;
  out[k + (utf16 == 2)] = (uint8_t)c; out[k + (utf16 != 2)] = (uint8_t)(c >> 8);
  k += 2; i += len;
 }
 return k - at;
}
/* An SRT file of exactly size bytes: numbered cues 2 s apart, each `lines` lines of the
 * phrase pair `which`; then blank lines up to the size. Returns the cue count. */
static uint32_t big_srt(uint8_t *out, uint32_t size, int which, unsigned lines, int utf16) {
 uint32_t at = 0, cues = 0, k;
 if (utf16) { out[0] = utf16 == 2 ? 0xFE : 0xFF; out[1] = utf16 == 2 ? 0xFF : 0xFE; at = 2; }
 for (;;) {
  char cue[2048];
  uint32_t ms = cues * 2000u, n, put;
  unsigned l;
  n = (uint32_t)snprintf(cue, sizeof cue, "%u\n%02u:%02u:%02u,%03u --> %02u:%02u:%02u,%03u\n", cues + 1, ms / 3600000u, ms / 60000u % 60u,
                         ms / 1000u % 60u, ms % 1000u, (ms + 1500u) / 3600000u, (ms + 1500u) / 60000u % 60u, (ms + 1500u) / 1000u % 60u, (ms + 1500u) % 1000u);
  for (l = 0; l < lines; l++) n += (uint32_t)snprintf(cue + n, sizeof cue - n, "%s\n", big_lines[which][l & 1]);
  n += (uint32_t)snprintf(cue + n, sizeof cue - n, "\n");
  CHECK(n < sizeof cue);
  if (!(put = big_put(out, at, size - (utf16 ? 2u : 0u), cue, n, utf16))) break;   /* room for one line end at least */
  at += put; cues++;
 }
 for (k = at; k < size; k++) out[k] = utf16 ? ((k - at) % 2 == (utf16 == 2) ? '\n' : 0) : '\n';
 return cues;
}
/* 190 000 one-line cues, a second each, with neither number nor blank line, the text
 * lengthened so the file is exactly size bytes */
static uint32_t big_tiny(uint8_t *out, uint32_t size, uint32_t cues) {
 uint32_t at = 0, i, skel = 0, extra;
 char line[96];
 for (i = 0; i < cues; i++) skel += (uint32_t)snprintf(line, sizeof line, "%u:%u:%u-->%u:%u:%u\nx\n", i / 3600, i / 60 % 60, i % 60, (i + 1) / 3600, (i + 1) / 60 % 60, (i + 1) % 60);
 CHECK(skel <= size);
 extra = size - skel;
 for (i = 0; i < cues; i++) {
  uint32_t more = extra / cues + (i < extra % cues), n = (uint32_t)snprintf(line, sizeof line, "%u:%u:%u-->%u:%u:%u\nx", i / 3600, i / 60 % 60, i % 60, (i + 1) / 3600, (i + 1) / 60 % 60, (i + 1) % 60);
  memcpy(out + at, line, n); at += n;
  memset(out + at, 'y', more); at += more;
  out[at++] = '\n';
 }
 CHECK(at == size);
 return cues;
}
static struct { const char *path; uint32_t cues, enc; } big_files[16];
static unsigned nbig;
static void big_add(const char *path, uint8_t *data, uint32_t n, uint32_t cues, uint32_t enc) {
 CHECK(nfiles < sizeof files / sizeof files[0] && nbig < sizeof big_files / sizeof big_files[0]);
 files[nfiles++] = (struct fake_file){path, data, n};
 big_files[nbig].path = path; big_files[nbig].cues = cues; big_files[nbig].enc = enc; nbig++;
}
static void big_make(void) {
 static const struct { const char *path; int which; unsigned lines; int utf16; uint32_t size, enc; } spec[] = {
  {"/mnt/usb/sub/big-utf8-sparse.srt", BL_UTF8, 6, 0, BIG_SIZE, UB_ST_ENC_UTF8},             /* T25 */
  {"/mnt/usb/sub/big-utf16le.srt", BL_UTF8, 2, 1, BIG_SIZE, UB_ST_ENC_UTF16LE},             /* T27 */
  {"/mnt/usb/sub/big-utf16be.srt", BL_UTF8, 2, 2, BIG_SIZE, UB_ST_ENC_UTF16BE},             /* T28 */
  {"/mnt/usb/sub/big-cp1250.srt", BL_CP1250, 2, 0, BIG_SIZE, UB_ST_ENC_CP1250},              /* T29 */
  {"/mnt/usb/sub/big-cp1251-dense.srt", BL_CP1251, 2, 0, BIG_SIZE, UB_ST_ENC_CP1251},        /* T30 */
  {"/mnt/usb/sub/big-cp1251-sparse.srt", BL_CP1251, 6, 0, BIG_SIZE, UB_ST_ENC_CP1251},       /* T31 */
  {"/mnt/usb/sub/big-cp1253.srt", BL_CP1253, 2, 0, BIG_SIZE, UB_ST_ENC_CP1253},              /* T32 */
  {"/mnt/usb/sub/big-cp1256.srt", BL_CP1256, 2, 0, BIG_SIZE, UB_ST_ENC_CP1256},              /* the gate's harness case */
  {"/mnt/usb/sub/big-koi8r.srt", BL_KOI8R, 2, 0, BIG_SIZE, 0},                               /* T33: read as KOI8-R by choice */
  {"/mnt/usb/sub/big-cp1251-minus1.srt", BL_CP1251, 2, 0, BIG_SIZE - 1u, UB_ST_ENC_CP1251}}; /* 4 MiB - 1 */
 unsigned i;
 for (i = 0; i < sizeof spec / sizeof spec[0]; i++) {
  uint8_t *d = malloc(spec[i].size);
  CHECK(d);
  big_add(spec[i].path, d, spec[i].size, big_srt(d, spec[i].size, spec[i].which, spec[i].lines, spec[i].utf16), spec[i].enc);
 }
 {
  uint8_t *d = malloc(BIG_SIZE);
  CHECK(d);
  big_add("/mnt/usb/sub/big-utf8-tiny.srt", d, BIG_SIZE, big_tiny(d, BIG_SIZE, 190000u), UB_ST_ENC_UTF8);   /* T26 */
 }
}
static uint32_t big_expect(const char *path, uint32_t *enc) {
 unsigned i;
 for (i = 0; i < nbig; i++) if (!strcmp(big_files[i].path, path)) { *enc = big_files[i].enc; return big_files[i].cues; }
 CHECK(0);
 return 0;
}
static char big_summary[400] = "4 MiB files: not run";
static uint32_t big_used_max, big_peak_before, big_peak_max;   /* the most heap in use after a load, for the summary */
static uint32_t big_heap_used(uint32_t *peak) {
 struct ub_st_stats st;
 memset(&st, 0, sizeof st); st.size = sizeof st;
 CHECK(!ub_text_lib.api->engine_stats(ub_text_lib.e, &st));
 if (peak) *peak = st.heap_peak;
 return st.heap_used;
}
/* READY with every cue, in the expected encoding, within the heap rule */
static void big_ready(const char *path, uint32_t enc_want) {
 struct ub_engine_now en;
 uint32_t enc_exp, cues = big_expect(path, &enc_exp), bom, used, peak;
 if (enc_want) enc_exp = enc_want;
 ready_now(&en);
 used = big_heap_used(&peak);
 if (used > big_used_max) big_used_max = used;
 if (peak > big_peak_max) big_peak_max = peak;
 if (!en.ready || en.failed || en.cues != cues || (enc_exp && text_encoding(&bom) != enc_exp) || used > BIG_HEAP_AFTER) {
  printf("subtitle_text_test: %s: ready %d failed %d (%s) cues %u of %u encoding %u of %u heap %u (peak %u)\n", path, en.ready, en.failed,
         ub_text_ctl.reason, en.cues, cues, text_encoding(&bom), enc_exp, used, peak);
  CHECK(0);
 }
}
/* D2 (TXT-HOST-TMPLAYER): the format comes from the content, never the name: TMPlayer in an .srt
 * READY with the cues of its source (times, ends, lines), SRT in sub.txt READY, MicroDVD refused
 * as not subtitles (stock refused it too); each through TEXT's own entry. */
static int text_cue(uint32_t i, int64_t a, int64_t b, const char *t) {
 struct ub_st_cue_view v;
 memset(&v, 0, sizeof v); v.size = sizeof v;
 return !ub_text_lib.api->subs_cue(ub_text_p.subs, i, &v) && v.start90k == a && v.end90k == b && v.bytes == strlen(t) && !memcmp(v.utf8, t, v.bytes);
}
static void formats_test(void) {
 struct ub_engine_now en;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 CHECK(!ub_text_start_ms("/mnt/usb/sub/tmplayer.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(en.ready && !en.failed && en.cues == 3 && text_log_has("TMPlayer"));
 CHECK(text_cue(0, 90000, 270000, "Pierwsza\nlinia") && text_cue(1, 270000, 720000, "Druga") && text_cue(2, 900000, 1350000, "Trzecia\njeszcze"));
 CHECK(!ub_text_start_ms("/mnt/usb/sub/sub.txt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(en.ready && !en.failed && en.cues == 2 && text_cue(0, 90000, 180000, "Z pliku .txt"));
 {   /* UTF-32 (D6): read, its encoding said; the text decoded */
  static const char *const p32[2] = {"/mnt/usb/sub/utf32le.srt", "/mnt/usb/sub/utf32be.srt"};
  uint32_t k, bom;
  for (k = 0; k < 2; k++) {
   CHECK(!ub_text_start_ms(p32[k], UB_TEXT_OWN, 255, 0, 0));
   run(50);
   ready_now(&en);
   CHECK(en.ready && !en.failed && en.cues == 1 && text_cue(0, 90000, 180000, "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87"));
   CHECK(text_encoding(&bom) == (k ? UB_ST_ENC_UTF32BE : UB_ST_ENC_UTF32LE) && bom == 4);
  }
 }
 /* D5: a file read with losses: READY, PARTIAL, every kind said, one log line each part; a file without: COMPLETE */
 CHECK(!ub_text_start_ms("/mnt/usb/sub/lossy.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(en.ready && !en.failed && en.cues == 4 && en.content == UB_CONTENT_PARTIAL &&
       en.lost == (UB_LOST_SKIPPED | UB_LOST_CUT | UB_LOST_REPLACED | UB_LOST_NOFONT | UB_LOST_RTL));
 CHECK(text_log_has("content lost in /mnt/usb/sub/lossy.srt: 2 cues or blocks that cannot show (1 lines shaped like timing do not parse), 1 cut at a limit, 1 bytes not valid"));
 /* dialogue shaped like a time ("10:30 -> 11:30") stays in its cue: counted, logged, never "content lost" */
 CHECK(!ub_text_start_ms("/mnt/usb/sub/dialogue.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(en.ready && en.cues == 1 && en.content == UB_CONTENT_COMPLETE && !en.lost && text_cue(0, 90000, 180000, "Pociag\n10:30 -> 11:30"));
 CHECK(text_log_has("timing-shaped lines read as text in /mnt/usb/sub/dialogue.srt: 1") && !text_log_has("content lost in /mnt/usb/sub/dialogue.srt"));
 /* U+FFFD (the invalid byte) has no glyph either: it is the first box; Hangul, Hebrew follow */
 CHECK(text_log_has("lossy.srt: 6 characters in 2 cues have no font (first U+FFFD)") && text_log_has("lossy.srt: 4 Hebrew or Arabic letters in 1 cues"));
 CHECK(!ub_text_start_ms("/mnt/usb/sub/sub.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(en.ready && en.cues == 4 && en.content == UB_CONTENT_COMPLETE && !en.lost);
 CHECK(!ub_text_start_ms("/mnt/usb/sub/mdvd.txt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 ready_now(&en);
 CHECK(!en.ready && en.failed && en.fail_code == UB_ENGINE_FAIL_PARSE && strstr(ub_text_ctl.reason, "not a subtitle file"));
 ub_text_stop("test");
 run(20);
 cases++;
}
static void big_files_test(void) {
 unsigned i;
 uint32_t t, cues;
 reset_all(); bind_api(); handoff(UB_TEXT_OWN, 1); playdat(-8, 0, 1);
 memset(ub_text_enc_mem, 0, sizeof ub_text_enc_mem);
 /* cold: each file in a new session (the previous one's cues freed first) */
 CHECK(!ub_text_start_ms("/mnt/usb/sub/sub.srt", UB_TEXT_OWN, 255, 0, 0));
 run(50);
 (void)big_heap_used(&big_peak_before);
 for (i = 0; i < nbig; i++) {
  if (!big_files[i].enc) continue;
  CHECK(!ub_text_start_ms(big_files[i].path, UB_TEXT_OWN, 255, 0, 0));
  run(50);
  big_ready(big_files[i].path, 0);
 }
 CHECK(big_expect("/mnt/usb/sub/big-utf8-tiny.srt", &t) >= 190000u && big_expect("/mnt/usb/sub/big-cp1251-dense.srt", &t) >= 30000u);
 /* warm, and drawn: the densest 8-bit file on the screen, read again as CP1251 by choice
  * while its cues are held (APPLIED), then the KOI8-R file read as KOI8-R by choice */
 CHECK(ub_hook_open("/mnt/usb/sub/big-cp1251-dense.srt") == 0 && text_on() && ub_hook_set_display(0) == 0);
 media_ms = 0; media_paused = 0; run(100);
 big_ready("/mnt/usb/sub/big-cp1251-dense.srt", 0);
 {
  uint32_t enc, last = big_expect("/mnt/usb/sub/big-cp1251-dense.srt", &enc) - 1u;
  seek_to((int64_t)last * 2000 + 200); run(300);                /* the file's last cue, about 19 h in */
  CHECK(nonzero(screen) > 1000);
 }
 CHECK(ub_text_choose_encoding(ub_text_ctl.key, UB_ST_ENC_CP1251, 0, ub_text_ctl.gen, play_gen(), &t) == 0 && outcome_after(t, 50) == UB_TEXT_CHOICE_APPLIED);
 big_ready("/mnt/usb/sub/big-cp1251-dense.srt", UB_ST_ENC_CP1251);
 CHECK(hook_close() == 0);
 CHECK(ub_hook_open("/mnt/usb/sub/big-koi8r.srt") == 0 && text_on());
 run(100);
 cues = ub_text_ctl.cues;
 CHECK(ub_text_choose_encoding(ub_text_ctl.key, UB_ST_ENC_KOI8R, 0, ub_text_ctl.gen, play_gen(), &t) == 0 && outcome_after(t, 50) == UB_TEXT_CHOICE_APPLIED);
 big_ready("/mnt/usb/sub/big-koi8r.srt", UB_ST_ENC_KOI8R);
 CHECK(cues == ub_text_ctl.cues);
 CHECK(hook_close() == 0);
 run(20);
 media_ms = -1;
 if (big_peak_max > BIG_HEAP_PEAK) { printf("subtitle_text_test: heap peak %u KiB over %u KiB\n", big_peak_max >> 10, BIG_HEAP_PEAK >> 10); CHECK(0); }
 snprintf(big_summary, sizeof big_summary, "4 MiB files: %u of 4 MiB (and 4 MiB - 1) READY with every cue (%u tiny, %u CP1251 dense), heap in use after a load at most %u KiB (rule %u MiB), heap peak %u KiB (%u KiB before the first), cold and warm",
        nbig, big_expect("/mnt/usb/sub/big-utf8-tiny.srt", &t), big_expect("/mnt/usb/sub/big-cp1251-dense.srt", &t), big_used_max >> 10, BIG_HEAP_AFTER >> 20,
        big_peak_max >> 10, big_peak_before >> 10);
 cases++;
}
int main(int argc, char **argv) {
 picker_world();
 CHECK(argc > 1);
 snprintf(font_path, sizeof font_path, "%s/f015003t.ttf", argv[1]);
 snprintf(font_dir, sizeof font_dir, "%s", argv[1]);
 snprintf(play_path, sizeof play_path, "/tmp/ub820-text-test/play_dat");
 snprintf(lock_path, sizeof lock_path, "/tmp/ub820-text-test/play_lock");
 mkdir("/tmp/ub820-text-test", 0700); mkdir(UB_TEXT_DIR, 0700);
 (void)text_dir_others(1);   /* an earlier run's records */
 {   /* the check sees a name that only starts like the library's */
  static const char stray[] = "x";
  write_file(UB_TEXT_DIR "/" UB_TEXT_LIB_PREFIX "status", stray, sizeof stray, 0600);
  CHECK(text_dir_others(0) == 1 && text_dir_others(1) == 1 && text_dir_others(0) == 0);
 }
 unlink(UB_LOG_FILE); unlink(UB_LOG_PREV);
 /* nothing from an earlier run that stopped part-way */
 room_off();
 unlink(UB_ST_BUNDLED_FONT_PREFIX "NotoSans-Regular.ttf");
 screen = calloc(1, 1920u * 1080u * 4u);
 CHECK(screen);
 files[nfiles++] = (struct fake_file){"/mnt/usb/sub/sub.srt", (const uint8_t *)srt, sizeof srt - 1};
 {   /* a .sup as far as PGS mode's probe reads it: one END segment */
  static const uint8_t sup[13] = {'P', 'G', 0, 0, 0, 0, 0, 0, 0, 0, 0x80, 0, 0};
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/movie.sup", sup, sizeof sup};
 }
 {   /* cues 20 ms and 500 ms apart */
  static const char gap[] = "1\n00:00:01,000 --> 00:00:02,000\nAla ma kota\n\n2\n00:00:02,020 --> 00:00:03,000\n\xc5\xb9\xc5\xbb\xc4\x86\xc4\x84 QXJ 789\n\n"
                            "3\n00:00:03,500 --> 00:00:04,000\nKoniec.\n\n4\n00:00:04,030 --> 00:00:04,500\nDalej.\n\n5\n00:00:04,545 --> 00:00:05,000\nKoniec dalej.\n\n"
                            "6\n00:00:05,070 --> 00:00:05,500\nNaprawde koniec.\n";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/gap.srt", (const uint8_t *)gap, sizeof gap - 1};
 }
 {   /* a cue every 2 s, 1.5 s long, for 82 s (as the 60 Hz pass's file on the player) */
  static char obs60[41 * 48];
  size_t k, at = 0;
  for (k = 0; k < 41; k++)
   at += (size_t)snprintf(obs60 + at, sizeof obs60 - at, "%u\n00:%02u:%02u,000 --> 00:%02u:%02u,500\nCue %u\n\n", (unsigned)k + 1,
                          (unsigned)(1 + 2 * k) / 60, (unsigned)(1 + 2 * k) % 60, (unsigned)(2 + 2 * k) / 60, (unsigned)(2 + 2 * k) % 60, (unsigned)k + 1);
  CHECK(at < sizeof obs60);
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/obs60.srt", (const uint8_t *)obs60, at};
 }
 {   /* the held clear at its edges */
  static const char held[] = "1\n00:00:00,500 --> 00:00:01,000\nAla\n\n2\n00:00:01,030 --> 00:00:01,500\nOla\n\n"
                             "3\n00:00:03,000 --> 00:00:03,500\nTrzy\n\n4\n00:00:03,550 --> 00:00:03,600\nCztery\n\n5\n00:00:03,620 --> 00:00:04,000\nPiec\n\n"
                             "6\n00:00:05,000 --> 00:00:05,500\nSzesc\n\n7\n00:00:05,520 --> 00:00:06,000\nSiedem\n\n"
                             "8\n00:00:36,300 --> 00:00:37,000\nOsiem\n\n9\n00:00:50,000 --> 00:00:50,500\nDziewiec\n\n10\n00:00:50,545 --> 00:00:51,000\nDziesiec\n\n"
                             "11\n00:01:00,500 --> 00:01:01,000\nJedenascie\n\n12\n00:01:01,030 --> 00:01:01,500\nDwanascie\n";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/held.srt", (const uint8_t *)held, sizeof held - 1};
 }
 {
  static uint8_t *big;
  size_t n = (4u << 20) + 100u, k;
  big = malloc(n);
  CHECK(big);
  for (k = 0; k + sizeof srt - 1 <= n; k += sizeof srt - 1) memcpy(big + k, srt, sizeof srt - 1);
  memset(big + k, '\n', n - k);
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/big.srt", big, n};
 }
 {   /* a subtitle file with no cue */
  static const char none[] = "\xEF\xBB\xBF\r\n\r\n";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/none.srt", (const uint8_t *)none, sizeof none - 1};
 }
 {   /* text, but no subtitle in it */
  static const char prose[] = "This is a README, not a subtitle file.\nIt has no timing line.\n";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/prose.srt", (const uint8_t *)prose, sizeof prose - 1};
 }
 {   /* zero bytes; three bytes of BOM pieces; a UTF-16 BOM with line ends */
  static const uint8_t zero[1], junk[3] = {0xFF, 0xFF, 0xFF}, blank16[6] = {0xFF, 0xFE, '\r', 0, '\n', 0};
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/zero.srt", zero, 0};
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/bomjunk.srt", junk, sizeof junk};
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/blank16.srt", blank16, sizeof blank16};
 }
 {   /* French in CP1252 on one line: CP1250 reads it as well (the chooser asks) */
  static const char ask[] = "1\x0A" "00:00:01,000 --> 00:00:02,000\x0ALes caract\xE8res sp\xE9" "ciaux du r\xE9pertoire.\x0A\x0A";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/ask.srt", (const uint8_t *)ask, sizeof ask - 1};
 }
 {   /* Polish in CP1250 (the manual encoding test) */
  static const char pl[] = "1\n00:00:01,000 --> 00:00:03,000\nZa\xBF\xF3\xB3\xE6 g\xEA\x9Cl\xB9 ja\x9F\xF1 i \x9Cmia\xB3o \xBF\xF3\xB3ty\n";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/pl1250.srt", (const uint8_t *)pl, sizeof pl - 1};
 }
 {   /* CJK and kana only: nothing of it in F015T */
  static const char cjk[] = "1\n00:00:01,000 --> 00:00:02,000\n\xe4\xbd\xa0\xe5\xa5\xbd\xef\xbc\x8c\xe4\xb8\x96\xe7\x95\x8c \xe3\x81\x8b\xe3\x81\xaa\n";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/cjk.srt", (const uint8_t *)cjk, sizeof cjk - 1};
 }
 {   /* timing lines, every cue empty */
  static const char blank_cues[] = "1\n00:00:01,000 --> 00:00:02,000\n\n2\n00:00:03,000 --> 00:00:04,000\n\n";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/blank_cues.srt", (const uint8_t *)blank_cues, sizeof blank_cues - 1};
 }
 {   /* D2 (gate T39-T41): TMPlayer in an .srt, SRT in a .txt, MicroDVD */
  static const char tmp[] = "00:00:01:Pierwsza|linia\n00:00:03:Druga\n0:00:10,1=Trzecia\n0:00:10,2=jeszcze\n";
  static const char srt_txt[] = "1\n00:00:01,000 --> 00:00:02,000\nZ pliku .txt\n\n2\n00:00:03,000 --> 00:00:04,000\nDwa\n";
  static const char mdvd[] = "{25}{50}MicroDVD\n{75}{100}nie\n";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/tmplayer.srt", (const uint8_t *)tmp, sizeof tmp - 1};
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/sub.txt", (const uint8_t *)srt_txt, sizeof srt_txt - 1};
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/mdvd.txt", (const uint8_t *)mdvd, sizeof mdvd - 1};
 }
 {   /* D5 (gate T44, T46, T49, T50-T52): a file that loads with losses of every kind */
  static char lossy[4096];
  int n = snprintf(lossy, sizeof lossy, "\xEF\xBB\xBF" "1\n00:00:01,000 --> 00:00:02,000\nZ\xff" "ly bajt\n\n"        /* invalid UTF-8: U+FFFD */
                   "2\n00:00:03,000 -> 00:00:04,000\nzgubiony\n\n"                                               /* a broken timing line */
                   "3\n00:00:06,000 --> 00:00:05,000\nwstecz\n\n"                                                /* ends before it starts */
                   "4\n00:00:07,000 --> 00:00:08,000\n\xea\xb0\x80 i \xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d\n\n"   /* Hangul, Hebrew */
                   "5\n00:00:09,000 --> 00:00:10,000\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n13\n14\n15\n16\n17\n\n"   /* 17 lines */
                   "6\n00:00:11,000 --> 00:00:12,000\nDobry\n");
  CHECK(n > 0 && n < (int)sizeof lossy);
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/lossy.srt", (const uint8_t *)lossy, (size_t)n};
 }
 {   /* dialogue shaped like a time, nothing lost */
  static const char dialogue[] = "1\n00:00:01,000 --> 00:00:02,000\nPociag\n10:30 -> 11:30\n";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/dialogue.srt", (const uint8_t *)dialogue, sizeof dialogue - 1};
 }
 {   /* D6 (gate T42/T43): UTF-32 by its BOM, little and big endian, with a letter beyond ASCII */
  static const char src[] = "1\n00:00:01,000 --> 00:00:02,000\nZa\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87\n";
  static uint8_t le[4 * sizeof src], be[4 * sizeof src];
  uint32_t n = 0, cp, i = 0, k;
  for (cp = 0xFEFF;; ) {
   for (k = 0; k < 4; k++) { le[n + k] = (uint8_t)(cp >> (8 * k)); be[n + k] = (uint8_t)(cp >> (8 * (3 - k))); }
   n += 4;
   if (i >= sizeof src - 1) break;
   cp = (uint8_t)src[i];
   if (cp >= 0xC0) { cp = (cp & 0x1Fu) << 6 | ((uint8_t)src[i + 1] & 0x3Fu); i += 2; } else i++;
  }
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/utf32le.srt", le, n};
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/utf32be.srt", be, n};
 }
 {   /* cue ends at fractions of a second (a clear due between two Draw seconds) */
  static const char reshow[] = "1\n00:00:01,200 --> 00:00:03,300\nPierwsza\n\n2\n00:00:06,500 --> 00:00:08,700\nDruga\n";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/reshow.srt", (const uint8_t *)reshow, sizeof reshow - 1};
 }
 {   /* the start's clock: a short cue, a gap, a long cue */
  static const char fresh[] = "1\n00:00:01,000 --> 00:00:01,200\nRaz\n\n2\n00:00:03,000 --> 00:00:04,000\nDwa\n";
  files[nfiles++] = (struct fake_file){"/mnt/usb/sub/fresh.srt", (const uint8_t *)fresh, sizeof fresh - 1};
 }
 big_make();
 ub_pgs_now_hook = sim_now; ub_pgs_sleep_hook = sim_sleep;
 sim_ms = 100000;
 ub_pgs_pf = &fake_pf; ub_text_pf = &fake_tpf;
 ops_begin();                     /* the one presenter on the fake X calls (set up again at every reset) */
 reference_init();
 shadow_retired_test();
 own_test();
 own_edges_test();
 room_test();
 restyle_hidden_cue_case();
 sync_ms_test();
 handover_test();
 race_test();
 soak60_test();
 obs60_profile_test();
 start_clock_test();
 held_clear_test();
 empty_srt_test();
 readiness_test();
 failure_test();
 big_files_test();
 formats_test();
 cjk_test();
 encoding_choice_test();
 engine_completion_test();
 ops_cases();
 sol_r1_text_case();
 sol_r1_room_case();
 sol5_no_clock_case();
 m1_case();
 m2_case();
 stop_in_wait_case();
 m6_case();
 seam_display_case();
 reshow_case();
 classic_height_test();
 CHECK(text_dir_others(0) == 0);  /* after every scenario's states, failures, re-reads and summaries */
 pr15_threads();                  /* last: its threads stay */
 printf("subtitle_text_test passed: %u scenarios; %s; shadow retired (handoff, start refused), D in ms (negative fractional, -5 min, +5 min clamped, new epochs, record seconds ignored once owned), own (native closed, exact pixels on 0x333, map ahead, partial Set_Attr records, Off/On, seek back, level, the facts without a status file, close), room (the STYLE pair and its generation incl. 32-bit ones, ROOM_ENGINE's facts, the controller's preview request with plate, bars and film cue, the picture recorded for ROOM_SHOWN, the request's number as its key, bundled font arriving, a look above 64 KiB refused, a stopped request's late picture not recorded, GREEN and its COMMIT scope), a look saved while the cue of now is off screen (the room's preview, the viewer's Off; paused) shown on it when it comes back, 60 Hz soak (glyphs warm after a restyle, a clear just before a cue merged, mapped through a gap), the output profile at 60 Hz (the player's HdrInfo 0 answers replayed through the observer: no restyle, redraw or drop on steady SDR; HDR10+ as PQ (8) restyles and redraws once, kept through a 0; DV (10) its own profile, DV to SDR (12) SDR), start clock (a cue that ended during the parse past, not dropped; a catch-up after the parse; an empty gap leaves the cold start to the first cue; the parse with no engine bound), readiness (cues, a valid file without cues, zero bytes, BOM bytes as text, a blank UTF-16 file, not subtitles, empty cues, over 4 MiB, unreadable, a window failure keeping ready, a new session and Stop clearing the receipt), held clear (a sample stall sends it, a pause before its submit keeps the cue, a delayed step past a missed cue, a restyle while held, a warm-up error, the 30 s idle deadline with a cue near, a 24p grid inherited), own edges (restyle at a boundary, a 200 ms stall with Draw repeating, pause before a committed boundary, paused 60 ms cue, second Open), handover (TEXT -> PGS -> TEXT -> PGS with play_dat stale and held), two threads (OPTIONS during PGS -> TEXT), failure (one retry, then recovery; size, library, unreadable file), CJK fallback (ZYXiHei mapped once, in place; ideographs drawn in Classic), encoding chooser per file (the record, applied with a new epoch, refused with the old text kept, overtaken, cancelled or overtaken mid re-read and a file changed in place: nothing installed, the controller's key, Not now, the choice again from memory and the stick's entry, the next file its own, gone, a parse failure reopened); through the one presenter and TEXT's source operations: own, own edges, room, 60 Hz soak and held clear with the same expectations, the handover (TEXT -> PGS -> TEXT -> PGS) and the two-thread switch with both sources bound in turn (each switch a new binding: the window kept and cleared once, nothing of the old session held), a slot finished for a retired session never READY, one published between an END's release and the retirement never drawn and freed by the next binding, a new session and a restart in place drawing only their own frames, the room's picture while Off and back to hidden, with no film clock its end and a new picture while Off (back to hidden), a refused preview commit while the next picture is not made (the presenter waits, nothing written) and while Off (never unmapped), no film answer to the presenter's no-clock prepare, the viewer's Set_DisplayMode inside Helper's RELOAD, inside Helper's display command and during a RELOAD's probe (the binding ends hidden), %u start/show/END cycles with the producer and the presenter on their own threads (%u slots published between an END's release and the retirement, held until the next binding)\n", cases, big_summary, (unsigned)PR15_CYCLES, pr15_held);
 return 0;
}
