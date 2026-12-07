/* Subtitle Settings (OPTIONS page 0xb, apl_dispsrv 1.82): its row types, read by 0x187f18
 * case 0xb from .data (0x2436f0, RW segment; a 16-byte slot, the next table is at 0x243700).
 * With Helper's modules the menu payload rewrites it in its own process, on apl_dispsrv's UI
 * thread (its timer on the main loop), where the stock builder runs too: a page build never
 * sees the table half written, and the table changes only where the hooks
 * that answer its new row (type 0x7e, subtitle_panel.h) are installed. The payload has a 1.82
 * variant only, so 1.85 is never touched. Rewritten only over the exact stock bytes; if the
 * payload is later removed, stock hides 0x7e (0x1877c4's default), so the table alone
 * changes nothing. Pure: tests/features/subtitles/ui/panel_rows_test.c. */
#ifndef UB_PANEL_ROWS_H
#define UB_PANEL_ROWS_H
#define PANEL_ROWS_ADDR 0x2436f0u
static const unsigned char panel_rows_stock[10]={0x0b,0x5f,0x4f,0x5a,0x5b,0x5c,0x5d,0x5e,0xff,0x00};
static const unsigned char panel_rows_new[10]={0x0b,0x5f,0x7e,0x5d,0x5e,0x4f,0x5a,0x5b,0x5c,0xff};   /* Character Code under Synchronization */
/* 1 rewritten, 0 already the new table, -1 not 1.82's table (left as it is) */
static int panel_rows_apply(unsigned char *table){
 if(!memcmp(table,panel_rows_new,sizeof panel_rows_new))return 0;
 if(memcmp(table,panel_rows_stock,sizeof panel_rows_stock))return -1;
 table[9]=0xff;   /* the end marker first: terminated at every step even so */
 memcpy(table,panel_rows_new,9);
 return 1;
}
#endif
