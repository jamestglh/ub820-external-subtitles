/* The subtitle brightness's one scale, with Helper: a percent (the viewer's, 0..100) and the level the engines draw with
 * (0..255: Classic's fill grey, PGS's colour scale). Relative RGB code intensity, not calibrated luminance. Exact
 * constant reciprocals avoid unsupported __aeabi_uidiv imports in the ARM payloads. Pure; bdplay and dispsrv. */
#ifndef UB_BRIGHTNESS_SCALE_H
#define UB_BRIGHTNESS_SCALE_H
#include <stdint.h>
static inline unsigned ub_brightness_level(unsigned percent){
 return (unsigned)(((uint64_t)(percent*255u+50u)*UINT64_C(0x51eb851f))>>37);
}
static inline unsigned ub_brightness_percent(unsigned level){
 return (unsigned)(((uint64_t)(level*100u+127u)*UINT64_C(0x80808081))>>39);
}
#endif
