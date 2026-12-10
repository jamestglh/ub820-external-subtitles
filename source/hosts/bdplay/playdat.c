/* play_dat in apl_meda_bdplay with Helper: the stock 8-byte
 * subtitle record /tmp/apl_play3dlib_play_dat.dat under the stock lock /tmp/apl_play3dlib_3ddynamic_lock. Stock
 * 0x1894c reads it after its own Open: {id 0, charcode b4, position -b0, font b2, sync b3}, each byte
 * sign-extended (ldrsb); byte5 == 1 means External On. The vendor also stores the external-caption toggle in
 * byte5. This unit is Helper's only writer of it (engage writes none): the natural Open's start
 * bytes from the start-up hint, the viewer's On/Off (b5) and D's mirror (b3). Helper holds the same lock and
 * writes only the bytes it changes, so the bytes it does not own (1, 6, 7) cannot be clobbered. Called on the
 * controller's thread only, which never waits: the lock is tried once without blocking, and a held lock
 * (the stock srt thread holds it about once a second for well under a millisecond) is the caller's busy. No
 * state. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include "hosts/bdplay/bdplay.h"

#ifndef UB_PLAY_DAT
#define UB_PLAY_DAT "/tmp/apl_play3dlib_play_dat.dat"
#define UB_PLAY_LOCK "/tmp/apl_play3dlib_3ddynamic_lock"
#endif

void ub_playdat_end(struct ub_playdat *h) {
 if(h->data_fd>=0)close(h->data_fd);
 if(h->lock_fd>=0){flock(h->lock_fd,8);close(h->lock_fd);}
}
/* The lock (one non-blocking try) and the record: 0 locked, -2 held right now, -1 unreadable. */
int ub_playdat_begin(struct ub_playdat *h) {
 unsigned long done=0;long n;int lf,fd;
 h->lock_fd=h->data_fd=-1;
 lf=open(UB_PLAY_LOCK,O_RDWR|O_CREAT|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC,0666);
 if(lf<0)return -1;
 if(flock(lf,2|4)!=0){close(lf);return -2;} /* held right now */
 fd=open(UB_PLAY_DAT,O_RDWR|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0){flock(lf,8);close(lf);return -1;}
 while(done<8) {
  n=read(fd,h->record+done,8-done);
  if(n<=0){close(fd);flock(lf,8);close(lf);return -1;}
  done+=(unsigned long)n;
 }
 h->lock_fd=lf;h->data_fd=fd;return 0;
}
int ub_playdat_write(struct ub_playdat *h,unsigned offset,unsigned char value) {
 return pwrite(h->data_fd,&value,1,offset)==1?0:-1;
}
/* One byte of play_dat under its lock. 0 written, -2 busy, -1 failed. */
int ub_playdat_set_byte5(unsigned char value) {
 struct ub_playdat h;int rc=ub_playdat_begin(&h);
 if(rc)return rc;
 rc=ub_playdat_write(&h,5,value);ub_playdat_end(&h);return rc;
}
/* play_dat b3 (the player's own sync row), written only when it differs (the controller's mirror of D; a held
 * lock is tried again on a later tick). 0, -2, -1. */
int ub_playdat_set_sync(int8_t sync) {
 unsigned char want=(unsigned char)sync;
 struct ub_playdat h;int rc=ub_playdat_begin(&h);
 if(rc)return rc;
 rc=h.record[3]==want?0:ub_playdat_write(&h,3,want);
 ub_playdat_end(&h);return rc;
}
/* The natural Open's start bytes from the start-up hint: b0 position and b2 size only with style (a file will be
 * drawn: they are its height and size), b3 sync seconds, b4 character code and, when on >= 0, b5 External On; the
 * other bytes as they are. Without style b0 and b2 stay the player's own: its Subtitle Settings show them, and with no
 * file the disc's own subtitles are the ones on screen. One pwrite of the whole record, only when a byte differs.
 * 0 written (or already so), -2 busy, -1 failed. */
int ub_playdat_start(int style,int8_t position,uint8_t size,int8_t sync,uint8_t code,int on) {
 struct ub_playdat h;unsigned char b[8];int rc=ub_playdat_begin(&h);
 if(rc)return rc;
 for(unsigned i=0;i<8;i++)b[i]=h.record[i];
 if(style){b[0]=(unsigned char)position;b[2]=size;}
 b[3]=(unsigned char)sync;b[4]=code;
 if(on>=0)b[5]=on?1:0;
 rc=0;
 for(unsigned i=0;i<8;i++)if(b[i]!=h.record[i]){rc=pwrite(h.data_fd,b,8,0)==8?0:-1;break;}
 ub_playdat_end(&h);return rc;
}
/* Stock 0x1894c's record after its own Open (one try: -2 busy, -1 unreadable). */
int ub_playdat_attrs(int32_t attributes[5],uint32_t *display) {
 struct ub_playdat h;int rc;
 if((rc=ub_playdat_begin(&h))!=0)return rc; /* -2 busy, -1 unreadable */
 ub_playdat_end(&h);
 /* field 4 (b3) is not a record field: D is Helper's (the controller's sync_ms), and b3 may
  * mirror it (the controller's sync_playdat_mirror) */
 attributes[0]=0;attributes[1]=(signed char)h.record[4];attributes[2]=-(int32_t)(signed char)h.record[0];
 attributes[3]=(signed char)h.record[2];attributes[4]=0;*display=h.record[5]==1;
 return 0;
}
