/* The firmware's output rate code as apl_meda_bdplay with Helper reads it (MOC_HDMIOUT_FrameRate, key 0x9b,
 * on the output-profile observer's thread, output_observer.h): 1 50 Hz, 2 60 Hz (59.94 or 60), 3 23.976 Hz,
 * 4 24.000 Hz (stock apl_dispsrv's own log of it, switch at 0x19bdb2). Pure functions of the code, shared by
 * the observer's log and the vsync grid's prior (vsync_grid.h); no state. */
#ifndef UB_OUTPUT_RATE_H
#define UB_OUTPUT_RATE_H

static inline const char *ub_rate_name(int code) {
 switch (code) {
 case 1: return "50 Hz"; case 2: return "60 Hz"; case 3: return "23.976 Hz"; case 4: return "24 Hz";
 default: return "unknown";
 }
}
/* The grid rates a code allows: bit i = ub_vsg_rates[i] (vsync_grid.h: 23.976, 24, 25, 29.97, 50, 59.94,
 * 60); 0 = no prior. */
static inline unsigned ub_rate_mask(int code) {
 switch (code) {
 case 1: return 1u << 4; case 2: return 1u << 5 | 1u << 6; case 3: return 1u << 0; case 4: return 1u << 1;
 default: return 0;
 }
}
#endif
