/* The start-up hint a test's engage would answer, for the controller tests that run no
 * engage (the controller's test seam ub_test_hint answers every ask at once). flags: UB_HINT_D_*; ms: the
 * autoload's D. The start bytes are the tests' own play_dat values (position -8, size 0, charcode 0) and start_on
 * is -1, so the intent comes from play_dat b5 as each test sets it; precision_on 1. Include after bdplay_units.h. */
#ifndef UB_TEST_HINT_FIXTURE_H
#define UB_TEST_HINT_FIXTURE_H
void ub_test_hint(const struct ub_bdplay_hint *h);
static void hint_fixture(uint32_t flags, const char *start_dir, const char *autoload, int32_t ms) {
 struct ub_bdplay_hint h;
 memset(&h, 0, sizeof h);
 h.disc_flags = flags; h.start_on = -1; h.start_position = -8; h.sync_ms = ms; h.start_sync = ub_sync_legacy(ms); h.precision_on = 1;
 if (flags & UB_HINT_D_MEMORY) { memcpy(h.disc_id, "0123456789abcdef0123456789abcdef", 33); h.known |= UB_HINT_K_DISC; }
 if (start_dir) snprintf(h.start_dir, sizeof h.start_dir, "%s", start_dir);
 if (autoload) snprintf(h.autoload, sizeof h.autoload, "%s", autoload);
 ub_test_hint(&h);
}
#endif
