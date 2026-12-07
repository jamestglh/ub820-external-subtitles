/* Every character encoding TEXT reads (libubsubtext's UB_ST_ENC_*), one row each, for every component that names
 * one (with Helper's modules): engage's memory of the choice on the stick (helper/encoding_memory.h), dispsrv's
 * Character Code row and window (ui/encoding.c). One table, so an encoding the library gains without a row fails
 * every build that expands it ("one vocabulary per wire value"). Not a bus body header: its words
 * change no wire byte.
 *
 *   X(value, stick, plain, words, advanced, unicode)
 *     value     the library's UB_ST_ENC_* (STATUS text_encoding, ENC_OFFER, SET_ENCODING, STORE_STAGE_ENC)
 *     stick     its name in sub/ub820_encodings.cfg: persisted on viewers' sticks, so never renamed
 *     plain     the Character Code row's value
 *     words     the window's Advanced list
 *     advanced  1: offered in Advanced (UTF-16 and UTF-32 are read by their BOM only: never chosen by hand)
 *     unicode   1: a Unicode form (nothing to choose)
 * Rows are in the Advanced list's order (by script family, the viewer's order), not by value. */
#ifndef UB_ENCODINGS_H
#define UB_ENCODINGS_H
#include <stdint.h>
#include "lib/subtext/include/ub_subtext.h"

#define UB_ENC_TABLE(X) \
 X(UB_ST_ENC_UTF8,        "utf-8",      "Unicode",                    "Unicode (UTF-8)",                 1, 1) \
 X(UB_ST_ENC_CP1250,      "cp1250",     "Central European (Windows)", "Central European (Windows-1250)", 1, 0) \
 X(UB_ST_ENC_ISO8859_2,   "iso8859-2",  "Central European (ISO)",     "Central European (ISO-8859-2)",   1, 0) \
 X(UB_ST_ENC_CP1252,      "cp1252",     "Western (Windows)",          "Western (Windows-1252)",          1, 0) \
 X(UB_ST_ENC_ISO8859_15,  "iso8859-15", "Western (ISO)",              "Western (ISO-8859-15)",           1, 0) \
 X(UB_ST_ENC_CP1251,      "cp1251",     "Cyrillic (Windows)",         "Cyrillic (Windows-1251)",         1, 0) \
 X(UB_ST_ENC_ISO8859_5,   "iso8859-5",  "Cyrillic (ISO)",             "Cyrillic (ISO-8859-5)",           1, 0) \
 X(UB_ST_ENC_KOI8R,       "koi8-r",     "Cyrillic (KOI8-R)",          "Cyrillic (KOI8-R)",               1, 0) \
 X(UB_ST_ENC_CP1253,      "cp1253",     "Greek (Windows)",            "Greek (Windows-1253)",            1, 0) \
 X(UB_ST_ENC_ISO8859_7,   "iso8859-7",  "Greek (ISO)",                "Greek (ISO-8859-7)",              1, 0) \
 X(UB_ST_ENC_CP1254,      "cp1254",     "Turkish (Windows)",          "Turkish (Windows-1254)",          1, 0) \
 X(UB_ST_ENC_ISO8859_9,   "iso8859-9",  "Turkish (ISO)",              "Turkish (ISO-8859-9)",            1, 0) \
 X(UB_ST_ENC_CP1257,      "cp1257",     "Baltic (Windows)",           "Baltic (Windows-1257)",           1, 0) \
 X(UB_ST_ENC_ISO8859_13,  "iso8859-13", "Baltic (ISO)",               "Baltic (ISO-8859-13)",            1, 0) \
 X(UB_ST_ENC_CP1255,      "cp1255",     "Hebrew",                     "Hebrew (Windows-1255)",           1, 0) \
 X(UB_ST_ENC_CP1256,      "cp1256",     "Arabic",                     "Arabic (Windows-1256)",           1, 0) \
 X(UB_ST_ENC_GB2312,      "gb2312",     "Chinese (GB2312)",           "Chinese (GB2312)",                1, 0) \
 X(UB_ST_ENC_UTF16LE,     "utf-16le",   "Unicode",                    "Unicode (UTF-16LE)",              0, 1) \
 X(UB_ST_ENC_UTF16BE,     "utf-16be",   "Unicode",                    "Unicode (UTF-16BE)",              0, 1) \
 X(UB_ST_ENC_UTF32LE,     "utf-32le",   "Unicode",                    "Unicode (UTF-32LE)",              0, 1) \
 X(UB_ST_ENC_UTF32BE,     "utf-32be",   "Unicode",                    "Unicode (UTF-32BE)",              0, 1)

/* The table is a bijection onto 1 .. UB_ST_ENC_COUNT - 1 (0, UNSUPPORTED, is "no encoding" and has no row): as many
 * rows as values, each in range, none twice (a repeated value is a repeated case label below). */
#define UB_ENC_ROW_ONE(v, s, p, w, a, u) + 1
#define UB_ENC_ROW_IN(v, s, p, w, a, u) && (v) > 0 && (v) < UB_ST_ENC_COUNT
#define UB_ENC_ROW_ADV(v, s, p, w, a, u) + (a)
enum { UB_ENC_ROWS = 0 UB_ENC_TABLE(UB_ENC_ROW_ONE), UB_ENC_ADVANCED = 0 UB_ENC_TABLE(UB_ENC_ROW_ADV) };
_Static_assert(UB_ENC_ROWS == UB_ST_ENC_COUNT - 1, "every encoding libubsubtext reads has one row in UB_ENC_TABLE");
_Static_assert(1 UB_ENC_TABLE(UB_ENC_ROW_IN), "a UB_ENC_TABLE row names a value the library does not have");
/* STATUS text_encoding carries the encoding in one byte (subtitle_ops.h UB_STATUS_ENC) */
_Static_assert(UB_ST_ENC_COUNT <= 256, "an encoding fits STATUS text_encoding's byte");

#define UB_ENC_ROW_STICK(v, s, p, w, a, u) case v: return s;
#define UB_ENC_ROW_PLAIN(v, s, p, w, a, u) case v: return p;
#define UB_ENC_ROW_UNICODE(v, s, p, w, a, u) case v: return u;
/* the stick's name of an encoding; 0 none (not one the library reads) */
static inline const char *ub_enc_stick_name(uint32_t e) { switch (e) { UB_ENC_TABLE(UB_ENC_ROW_STICK) default: return 0; } }
/* the row's plain words; 0 none */
static inline const char *ub_enc_plain(uint32_t e) { switch (e) { UB_ENC_TABLE(UB_ENC_ROW_PLAIN) default: return 0; } }
/* 1 a Unicode form; 0 a code page, or none */
static inline int ub_enc_unicode(uint32_t e) { switch (e) { UB_ENC_TABLE(UB_ENC_ROW_UNICODE) default: return 0; } }
#endif
