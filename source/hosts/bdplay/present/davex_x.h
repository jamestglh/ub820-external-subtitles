/* The presenter's X11, Xdx and UCDD calls bound to apl_meda_bdplay's own imports (libX11 6.2, libXdavex,
 * libucdd): the one place outside davex_screen.h's primitives that names them, so
 * the window's calls live under hosts/bdplay/present/ only. Signatures as stock 1.82
 * calls them (esl_tst_PreDisplay 0x1e254, 0x21828; 1.85 identical). The payload's controller
 * (present/host_rt.c) hands ub_dvx_x_firmware to the DAVEX runtime (davex_rt.h); host tests bind fakes instead and
 * never include this file. */
#ifndef UB_DAVEX_X_H
#define UB_DAVEX_X_H
#include <stdint.h>
#include "hosts/bdplay/present/davex_screen.h"
#ifdef UB_HOST_TEST
#error "davex_x.h binds the firmware's libraries: host tests bind fakes"
#endif
extern void *XOpenDisplay(const char *);
extern unsigned long XDefaultRootWindow(void *);
extern unsigned long XCreateSimpleWindow(void *, unsigned long, int, int, unsigned, unsigned, unsigned, unsigned long, unsigned long);
extern int XdxSetLayer(void *, unsigned long, int);
extern int XdxSetWindowBuffer(void *, unsigned long, int, uint32_t, int, int, int);
extern int XdxUpdateWindow(void *, unsigned long, void *, int);
extern int XMapWindow(void *, unsigned long);
extern int XUnmapWindow(void *, unsigned long);
extern int XDestroyWindow(void *, unsigned long);
extern int XSync(void *, int);
extern int XFlush(void *);
extern int XCloseDisplay(void *);
extern void *XSetErrorHandler(void *);
extern int UCDD_Map_Mem(uint32_t);
extern int UCDD_Get_MemInfo(uint32_t, void *);
extern int UCDD_Unmap_Mem(uint32_t);
/* Native memtrans (0x1db88) accepts only addresses at or above 0x80000000 and maps them to themselves: the
 * UCDD address is the process's own pointer. */
static uint8_t *ub_dvx_buffer_address(uint32_t a) { return a >= 0x80000000u ? (uint8_t *)(uintptr_t)a : 0; }
static const struct ub_dvx_x ub_dvx_x_firmware = {
 XOpenDisplay, XDefaultRootWindow, XCreateSimpleWindow, XdxSetLayer, XdxSetWindowBuffer, XdxUpdateWindow,
 XMapWindow, XUnmapWindow, XDestroyWindow, XSync, XCloseDisplay, XSetErrorHandler,
 UCDD_Map_Mem, UCDD_Get_MemInfo, UCDD_Unmap_Mem, ub_dvx_buffer_address, XFlush
};
#endif
