/* The output-profile observer of apl_meda_bdplay (with Helper): the one
 * reader of the firmware's monitor attributes, on a thread of its own, never on a presentation deadline.
 *
 * Two queries through the stock RPC _MOC_GetMonitorAttributes (the platform's moc_get), each with its own
 * validity and policy:
 *   - FrameRate 0x9b (with VideoFormat 0x9a) every UB_OBS_RATE_PERIOD_MS while subtitles are shown; after
 *     UB_OBS_RATE_GIVE_UP failures in a row it is not asked again in this process (stage 1's rule);
 *   - HdrInfo 0x104 every UB_OBS_HDR_PERIOD_MS while TEXT is configured; a recognised answer (1..12: SDR, HDR or DV,
 *     ub_obs_hdr_profile)
 *     is kept through up to UB_OBS_HDR_FAILS - 1 failures in a row; the UB_OBS_HDR_FAILS-th makes it unknown
 *     and the query backs off to every UB_OBS_HDR_BACKOFF_MS, never given up. An answer of 0 names no profile
 *     and changes nothing (ub_obs_hdr_query).
 * Shared failure domain, stated: both are calls into the same RPC; one that blocks blocks the other.
 *
 * The result is one struct ub_output_snap (features/subtitles/model/sub_present.h) published with a
 * single-writer sequence lock (platform/os/seqlock.h): the observer thread writes (tests call ub_obs_step / the one-shot queries
 * directly), any thread reads with ub_obs_read (3 bounded tries). Readers age the rate out themselves with
 * rate_at_ms (pgs_mode.h's ub_pgs_moc_now), so a stopped observer never leaves a stale prior.
 *
 * What it calls outside itself is its host (struct ub_obs_host: the clock its query is timed with, the two
 * logs), bound by its owner (hosts/bdplay/present/host_rt.c) before the observer thread starts;
 * the rate vocabulary is output_rate.h's. */
#ifndef UB_OUTPUT_OBSERVER_H
#define UB_OUTPUT_OBSERVER_H
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include "features/subtitles/model/sub_present.h"
#include "platform/os/seqlock.h"
#include "hosts/bdplay/present/output_rate.h"

#define UB_OBS_RATE_PERIOD_MS 500u
#define UB_OBS_RATE_GIVE_UP 5u
#define UB_OBS_HDR_PERIOD_MS 1000u
#define UB_OBS_HDR_FAILS 5u
#define UB_OBS_HDR_BACKOFF_MS 30000u

/* the published snapshot: a u32 sequence (odd while written) and the snapshot's eight u32 words */
static struct { uint32_t seq; uint32_t w[sizeof(struct ub_output_snap) / 4u]; } ub_obs_pub;
_Static_assert(sizeof(struct ub_output_snap) == sizeof ub_obs_pub.w, "the snapshot is copied as u32 words");

/* the observer's own state (its thread only; tests reset it) */
static struct {
 struct ub_output_snap cur;
 uint32_t rate_fails, hdr_fails;
 int rate_off;                 /* given up (or no moc_get) */
 int hdr_raw, hdr_logged;      /* the last raw HdrInfo answer kept (0 none); the last one logged + 1 */
 int hdr_zero_logged;          /* an answer of 0 was logged since hdr_raw last changed */
 uint64_t rate_next, hdr_next;
} ub_obs;

static void ub_obs_publish(const struct ub_output_snap *s) {
 uint32_t w[sizeof ub_obs_pub.w / 4u];
 memcpy(w, s, sizeof w);
 ub_seq_write(&ub_obs_pub.seq, ub_obs_pub.w, w, sizeof w / 4u);
}
/* 0: a stable copy in *out; -1: none yet, or 3 tries met a write in progress (*out untouched: the caller
 * keeps what it had). Any thread. */
static int ub_obs_read(struct ub_output_snap *out) {
 uint32_t w[sizeof ub_obs_pub.w / 4u];
 if (ub_seq_read(&ub_obs_pub.seq, ub_obs_pub.w, w, sizeof w / 4u, 0)) return -1;
 memcpy(out, w, sizeof w);
 return 0;
}
static int (*ub_obs_moc)(void *pairs, int count);    /* the platform's _MOC_GetMonitorAttributes, 0 = none */
/* The observer's host: monotonic ms (its query's duration), the FrameRate lines' log (the PGS channel in the
 * payload) and the HdrInfo lines' log (TEXT's). Unbound: no time, no log. */
struct ub_obs_host {
 uint64_t (*ms)(void);
 void (*rate_log)(const char *fmt, ...);
 void (*hdr_log)(const char *fmt, ...);
};
static struct ub_obs_host ub_obs_host;
static void ub_obs_bind(const struct ub_obs_host *h) { ub_obs_host = *h; }   /* before the observer thread starts */
static uint64_t ub_obs_ms(void) { return ub_obs_host.ms ? ub_obs_host.ms() : 0; }
#define UB_OBS_RATE_LOG(...) do { if (ub_obs_host.rate_log) ub_obs_host.rate_log(__VA_ARGS__); } while (0)
#define UB_OBS_HDR_LOG(...) do { if (ub_obs_host.hdr_log) ub_obs_host.hdr_log(__VA_ARGS__); } while (0)
/* The profile of an HdrInfo value (the enum at ub_obs_hdr_query), as stock apl_dispsrv classes the output: its
 * HDR-key handler apl_ds_smngbr_dlnadmr_hdr_press_recv (0x195168, 1.82 and 1.85) has one class for the outputs
 * the player grades in PQ or HLG {2, 4, 6, 8, 11} (apl_ds_smngbr_SaveHDMIOutputInfo 0x19bbd4 the same set), one
 * branch each for HDR10+ (7) and Dolby Vision (10), and one for the rest; 1, 3, 5, 9, 12 are SDR out (the
 * source converted). 7 is HDR10+ unconverted: PQ, so HDR. 10 is the Dolby Vision signal itself: DV, the style
 * profile Helper keeps for it (the room's "Dolby Vision only"; with no DV-only setting it draws as the base
 * look, as SDR does). 0 and anything else: no profile (-1). */
static int ub_obs_hdr_profile(int raw) {
 switch (raw) {
 case 1: case 3: case 5: case 9: case 12: return UB_PROFILE_SDR;
 case 2: case 4: case 6: case 7: case 8: case 11: return UB_PROFILE_HDR;
 case 10: return UB_PROFILE_DV;
 default: return -1;
 }
}
static const char *ub_obs_profile_name(int valid, uint32_t prof) {
 return !valid ? "unknown" : prof == UB_PROFILE_HDR ? "hdr" : prof == UB_PROFILE_DV ? "dv" : "sdr";
}

/* One FrameRate query (whatever the cadence), published at now. */
static void ub_obs_rate_query(uint64_t now) {
 struct { uint16_t key; int16_t value; } p[2] = {{0x9a, 0x5a5a}, {0x9b, 0x5a5a}};
 uint64_t t0;
 int rc;
 if (!ub_obs_moc || ub_obs.rate_off) return;
 t0 = ub_obs_ms();
 rc = ub_obs_moc(p, 2);
 if (ub_obs_ms() - t0 > 200) UB_OBS_RATE_LOG("firmware output rate: the MOC query took %llu ms", (unsigned long long)(ub_obs_ms() - t0));
 if (rc || p[1].value == 0x5a5a || p[1].value <= 0) {
  if (++ub_obs.rate_fails >= UB_OBS_RATE_GIVE_UP) {
   ub_obs.rate_off = 1;
   UB_OBS_RATE_LOG("firmware output rate: MOC query failed %u times (rc %d, value %d), not asked again", ub_obs.rate_fails, rc, p[1].value);
  }
  return;
 }
 ub_obs.rate_fails = 0;
 if ((uint32_t)p[1].value != ub_obs.cur.rate_code || !ub_obs.cur.rate_valid) {
  UB_OBS_RATE_LOG("firmware output rate: FrameRate %d (%s), VideoFormat %d", p[1].value, ub_rate_name(p[1].value), p[0].value);
  ub_obs.cur.rev++;
 }
 ub_obs.cur.rate_code = (uint32_t)p[1].value; ub_obs.cur.rate_valid = 1; ub_obs.cur.rate_at_ms = (uint32_t)now;
 ub_obs_publish(&ub_obs.cur);
}
/* One HdrInfo query (whatever the cadence), published at now.
 * HdrInfo is mocserver's EOTF of the HDMI output (stock, 1.82 and 1.85: same code): Get answers the stored
 * word (_MOC_GetMonitorAttributes 0x1b184); its one writer while running is moc_hdmi_notify_outstatus
 * (0x20ed4, the store at 0x20fb4), on each change of the HDMI TX status. 1 SDR, 2 PQ, 3 PQ->SDR, 4 HLG,
 * 5 HLG->SDR, 6 HLG->PQ, 7 HDR10+, 8 HDR10+->PQ, 9 HDR10+->SDR, 10 DV, 11 DV->PQ, 12 DV->SDR (its own trace,
 * 0x2067c); 0 is "invalid": no output port active, or a TX status it does not know (0x1fea4), and the value
 * before the first notify. So 0 is no profile, never SDR: the profile in force stays (none: unknown), and
 * it is logged once until the kept answer changes. Observed on the player (fw 1.82, with Helper): at 60 Hz
 * output it answers 0 for about a second every 4 s while the output stays SDR. */
static void ub_obs_hdr_query(uint64_t now) {
 struct { uint16_t key; int16_t value; } q[1] = {{0x104, 0x5a5a}};
 int prof, valid;
 if (!ub_obs_moc) return;
 if (!ub_obs_moc(q, 1) && q[0].value != 0x5a5a && q[0].value >= 0) {
  ub_obs.hdr_fails = 0;
  if (q[0].value) ub_obs.hdr_raw = q[0].value;
  else if (!ub_obs.hdr_zero_logged) {
   ub_obs.hdr_zero_logged = 1;
   UB_OBS_HDR_LOG("output profile: HdrInfo 0 (no valid output state): the profile stays %s", ub_obs_profile_name((int)ub_obs.cur.hdr_valid, ub_obs.cur.hdr_profile));
  }
 } else if (++ub_obs.hdr_fails >= UB_OBS_HDR_FAILS) {
  if (ub_obs.hdr_fails == UB_OBS_HDR_FAILS) UB_OBS_HDR_LOG("output profile: MOC HdrInfo failed %u times; unknown, asked again every 30 s", ub_obs.hdr_fails);
  ub_obs.hdr_raw = 0; ub_obs.hdr_next = now + UB_OBS_HDR_BACKOFF_MS;
 }
 prof = ub_obs_hdr_profile(ub_obs.hdr_raw);
 valid = prof >= 0;
 if (ub_obs.hdr_logged != ub_obs.hdr_raw + 1) {
  ub_obs.hdr_logged = ub_obs.hdr_raw + 1; ub_obs.hdr_zero_logged = 0;
  /* hdr_raw is 0 again only through failures, which have their own line */
  if (ub_obs.hdr_raw) UB_OBS_HDR_LOG("output profile: HdrInfo %d -> %s", ub_obs.hdr_raw, ub_obs_profile_name(valid, (uint32_t)prof));
 }
 if ((uint32_t)valid != ub_obs.cur.hdr_valid || (valid && (uint32_t)prof != ub_obs.cur.hdr_profile)) ub_obs.cur.rev++;
 ub_obs.cur.hdr_valid = (uint32_t)valid; ub_obs.cur.hdr_profile = valid ? (uint32_t)prof : 0; ub_obs.cur.hdr_at_ms = (uint32_t)now;
 ub_obs_publish(&ub_obs.cur);
}
/* One observer pass at monotonic ms now: each query when its own cadence is due and it is wanted.
 * Returns the ms until the next pass should run. */
static unsigned ub_obs_step(uint64_t now, int want_rate, int want_hdr) {
 if (want_rate && !ub_obs.rate_off && now >= ub_obs.rate_next) { ub_obs_rate_query(now); ub_obs.rate_next = now + UB_OBS_RATE_PERIOD_MS; }
 if (want_hdr && now >= ub_obs.hdr_next) {
  ub_obs_hdr_query(now);
  if (ub_obs.hdr_next <= now) ub_obs.hdr_next = now + UB_OBS_HDR_PERIOD_MS;   /* a backoff set above stays */
 }
 return UB_OBS_RATE_PERIOD_MS;
}
/* Process start (or a test): nothing known, nothing published. */
static void ub_obs_reset(int (*moc_get)(void *, int)) {
 memset(&ub_obs, 0, sizeof ub_obs);
 ub_obs.hdr_logged = 1;   /* hdr_raw 0 (none yet) needs no line */
 memset(&ub_obs_pub, 0, sizeof ub_obs_pub);
 ub_obs_moc = moc_get;
 ub_obs.rate_off = !moc_get;
}
#endif
