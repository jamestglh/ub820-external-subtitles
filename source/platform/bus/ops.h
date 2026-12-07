/* The bus registry: op and topic families, and the headers
 * that declare op and topic bodies. Numbers inside a family are assigned here when the family's
 * contract freezes; until then a family has no ops beyond the core ones in wire.h.
 *
 * The body headers listed in UB_BUS_BODY_HEADERS feed the bus digest of the build id (build.py
 * reads the list): a change of one of them needs a full build, as a change under
 * platform/bus/ does. One UB_BUS_BODY_HEADER("path from source/") per header.
 */
#ifndef UB_BUS_OPS_H
#define UB_BUS_OPS_H

/* An op or topic number is u16; its high byte is the family of the owning contract. */
#define UB_BUS_FAMILY(op)        ((unsigned)(op) >> 8)
#define UB_BUS_FAMILY_CORE       0x00u   /* the bus: wire.h's RECEIPT_GET, DUMP, TRACE */
#define UB_BUS_FAMILY_SYSTEM     0x01u   /* engage: settings, actions, system reports */
#define UB_BUS_FAMILY_STORE      0x02u   /* engage: the stick store */
#define UB_BUS_FAMILY_STYLE      0x03u   /* engage: the subtitle look */
#define UB_BUS_FAMILY_SUBTITLE   0x04u   /* bdplay's controller */
#define UB_BUS_FAMILY_AUDIO      0x05u   /* reserved, refused (E_OP) in v1 */
#define UB_BUS_FAMILY_STAGE2     0x06u   /* reserved, refused (E_OP) in v1 */

/* SYSTEM (0x01): assigned at the freeze of the overlay contract */
#define UB_SYS_POWER_REPORT      0x0101u /* REPORT, role MGR: apl_mgr's auto power-off result (features/power/power_report.h) */
/* SYSTEM and STYLE: settings and actions. Every
 * mutation here is family 0 (answered in the handler); bodies in platform/supervisor/system_wire.h
 * and features/subtitles/model/style_wire.h. Op and topic numbers are separate spaces. */
#define UB_SYS_SET_OPTION        0x0102u /* MUTATE family 0, roles DISPSRV | SETTING, 8 B, coalesce key = option */
#define UB_SYS_ACTION            0x0103u /* MUTATE family 0, roles DISPSRV | SETTING, 4 B */
#define UB_SYS_TOPIC             0x0101u /* EVENT, roles DISPSRV | SETTING | CTL, <= 1792 B (UB_SYS_TOPIC_MAX) */
/* SYSTEM: bdplay's start-up hint, answered by engage's subtitles module from RAM; body
 * features/subtitles/model/bdplay_wire.h */
#define UB_SYS_BDPLAY_HINT       0x0120u /* QUERY, roles BDPLAY | CTL, request 6 B, answer 592 B */
/* SYSTEM: the native EV debug request, served by
 * engage's native_events module (platform/delivery/module.c) only in a diagnostic build (UB_CTL_MUTATIONS, build.py
 * experiment ctl_mutations); a public build does not serve it (E_OP). Sent by engage ctl diag native-ev on|off.
 * Body 1 B: +0 u8 on (0 off, 1 on; any other value R_VALUE). DONE (no body) once launch.cfg carries it. */
#define UB_SYS_DIAG_NATIVE_EV    0x0121u /* MUTATE family 0, role CTL (diagnostic builds), 1 B */
#define UB_SYS_DIAG_NATIVE_EV_BYTES 1u
/* reserved, not registered: 0x0106 a reset of Helper's settings (no consumer yet) */
/* STORE (numbers in platform/store/store_wire.h):
 * 0x0201 STORE_COMMIT_SUBMEM, MUTATE in the deferred family S1 below, role BDPLAY; 0x0203 STORE_STAGE_SUBMEM and 0x0204
 * STORE_STAGE_ENC, MUTATE family 0, role BDPLAY; 0x0202 reserved (refused E_OP); 0x0210 STORE_GET. Deltas in
 * features/subtitles/model/bdplay_wire.h. */
#define UB_STORE_FAMILY_S1       1u      /* engage.sock's deferred family of STORE_COMMIT_SUBMEM: one pending per session */
#define UB_STYLE_SAVE            0x0301u /* MUTATE family 0, role DISPSRV, 96 B */
#define UB_STYLE_TOPIC           0x0301u /* EVENT, roles DISPSRV | BDPLAY (TEXT's saved look) | CTL, 144 B */
/* STYLE: bdplay's GREEN brightness save, deferred
 * in engage.sock's family G until its CONFIG change and its look generation settle; body features/subtitles/model/style_wire.h */
#define UB_STYLE_GREEN_COMMIT    0x0302u /* MUTATE family UB_STYLE_FAMILY_G, role BDPLAY, 12 B, defer_max_ms 30 000 */
#define UB_STYLE_FAMILY_G        2u      /* engage.sock's deferred family of STYLE_GREEN_COMMIT: one pending per session */
#define UB_STYLE_GREEN_DEFER_MS  30000u

/* engage.sock's topic table. A client subscribes by index in its server's table (bit i = entry i,
 * bus.h), not by topic number, and entry 0 is the RECEIPT topic every session gets. The order is
 * fixed here; a new topic is appended, an index is never reused or moved. */
#define UB_ENGAGE_TOPIC_RECEIPT      0u   /* UB_BUS_TOPIC_RECEIPT */
#define UB_ENGAGE_TOPIC_SYSTEM       1u   /* UB_SYS_TOPIC */
#define UB_ENGAGE_TOPIC_STORE_STATE  2u   /* UB_STORE_TOPIC_STATE (platform/store/store_wire.h) */
#define UB_ENGAGE_TOPIC_STYLE        3u   /* UB_STYLE_TOPIC */
#define UB_ENGAGE_TOPIC_COUNT        4u
#define UB_ENGAGE_SUB_SYSTEM         (1u << UB_ENGAGE_TOPIC_SYSTEM)
#define UB_ENGAGE_SUB_STORE_STATE    (1u << UB_ENGAGE_TOPIC_STORE_STATE)
#define UB_ENGAGE_SUB_STYLE          (1u << UB_ENGAGE_TOPIC_STYLE)

/* SUBTITLE (0x04): the op and
 * topic numbers are the ones frozen in features/subtitles/model/subtitle_ops.h (UB_SUB_*, family 0x04), served by
 * bdplay's controller on bdplay.sock; bodies in features/subtitles/model/subtitle_wire.h. ROOM_PREVIEW, ROOM_STOP and
 * the ROOM_ENGINE and ROOM_SHOWN topics are for role DISPSRV; TEXT_STATUS is never
 * published.
 * bdplay.sock's topic table, in the order of engage's above (entry 0 RECEIPT; appended, never moved): */
#define UB_BDPLAY_TOPIC_RECEIPT      0u   /* UB_BUS_TOPIC_RECEIPT */
#define UB_BDPLAY_TOPIC_STATUS       1u   /* UB_SUB_T_STATUS */
#define UB_BDPLAY_TOPIC_CATALOGUE    2u   /* UB_SUB_T_CATALOGUE */
#define UB_BDPLAY_TOPIC_ENC_OFFER    3u   /* UB_SUB_T_ENC_OFFER */
#define UB_BDPLAY_TOPIC_ROOM_ENGINE  4u   /* UB_SUB_T_ROOM_ENGINE */
#define UB_BDPLAY_TOPIC_ROOM_SHOWN   5u   /* UB_SUB_T_ROOM_SHOWN */
#define UB_BDPLAY_TOPIC_COUNT        6u
#define UB_BDPLAY_SUB_STATUS         (1u << UB_BDPLAY_TOPIC_STATUS)
#define UB_BDPLAY_SUB_CATALOGUE      (1u << UB_BDPLAY_TOPIC_CATALOGUE)
#define UB_BDPLAY_SUB_ENC_OFFER      (1u << UB_BDPLAY_TOPIC_ENC_OFFER)
#define UB_BDPLAY_SUB_ROOM_ENGINE    (1u << UB_BDPLAY_TOPIC_ROOM_ENGINE)
#define UB_BDPLAY_SUB_ROOM_SHOWN     (1u << UB_BDPLAY_TOPIC_ROOM_SHOWN)

/* Op-body and topic-body headers. */
#define UB_BUS_BODY_HEADERS  UB_BUS_BODY_HEADER("features/power/power_report.h")                              UB_BUS_BODY_HEADER("platform/supervisor/system_wire.h")                              UB_BUS_BODY_HEADER("features/subtitles/model/style_wire.h")                              UB_BUS_BODY_HEADER("features/subtitles/model/bdplay_wire.h")                              UB_BUS_BODY_HEADER("features/subtitles/model/subtitle_ops.h")                              UB_BUS_BODY_HEADER("features/subtitles/model/subtitle_wire.h")

#endif
