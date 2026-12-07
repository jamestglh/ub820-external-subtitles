/* Ed25519 public key from its 32-byte private seed, so a stored host key can
 * be checked: its public half must be the one its private half makes. A key
 * whose halves disagree still loads in Dropbear, but every client then
 * rejects the server's signatures.
 *
 * The arithmetic is TweetNaCl 20140427 (public domain, https://tweetnacl.cr.yp.to/),
 * the same code Dropbear 2022.83 uses to make the key (curve25519.c,
 * dropbear_ed25519_make_key). Only the base-point multiplication is kept;
 * negative values are scaled by multiplication instead of a left shift. */
#ifndef UB_ED25519_PUB_H
#define UB_ED25519_PUB_H
#include <stdint.h>
#include <string.h>
#include "sha512crypt.h"

typedef int64_t ub_ed_gf[16];
static const ub_ed_gf ub_ed_gf0,ub_ed_gf1={1},
 ub_ed_d2={0xf159,0x26b2,0x9b94,0xebd6,0xb156,0x8283,0x149a,0x00e0,0xd130,0xeef3,0x80f2,0x198e,0xfce7,0x56df,0xd9dc,0x2406},
 ub_ed_x={0xd51a,0x8f25,0x2d60,0xc956,0xa7b2,0x9525,0xc760,0x692c,0xdc5c,0xfdd6,0xe231,0xc0a4,0x53fe,0xcd6e,0x36d3,0x2169},
 ub_ed_y={0x6658,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666};

static void ub_ed_set(ub_ed_gf r,const ub_ed_gf a){for(int i=0;i<16;i++)r[i]=a[i];}
static void ub_ed_carry(ub_ed_gf o){
 for(int i=0;i<16;i++){
  int64_t c;
  o[i]+=(int64_t)1<<16;
  c=o[i]>>16;
  o[(i+1)*(i<15)]+=c-1+37*(c-1)*(i==15);
  o[i]-=c*65536;
 }
}
static void ub_ed_select(ub_ed_gf p,ub_ed_gf q,int b){
 int64_t c=~((int64_t)b-1);
 for(int i=0;i<16;i++){int64_t t=c&(p[i]^q[i]);p[i]^=t;q[i]^=t;}
}
static void ub_ed_pack25519(uint8_t *o,const ub_ed_gf n){
 ub_ed_gf m,t;int i,j,b;
 for(i=0;i<16;i++)t[i]=n[i];
 ub_ed_carry(t);ub_ed_carry(t);ub_ed_carry(t);
 for(j=0;j<2;j++){
  m[0]=t[0]-0xffed;
  for(i=1;i<15;i++){m[i]=t[i]-0xffff-((m[i-1]>>16)&1);m[i-1]&=0xffff;}
  m[15]=t[15]-0x7fff-((m[14]>>16)&1);
  b=(int)((m[15]>>16)&1);
  m[14]&=0xffff;
  ub_ed_select(t,m,1-b);
 }
 for(i=0;i<16;i++){o[2*i]=(uint8_t)(t[i]&0xff);o[2*i+1]=(uint8_t)((t[i]>>8)&0xff);}
}
static uint8_t ub_ed_parity(const ub_ed_gf a){uint8_t d[32];ub_ed_pack25519(d,a);return d[0]&1;}
static void ub_ed_add_gf(ub_ed_gf o,const ub_ed_gf a,const ub_ed_gf b){for(int i=0;i<16;i++)o[i]=a[i]+b[i];}
static void ub_ed_sub_gf(ub_ed_gf o,const ub_ed_gf a,const ub_ed_gf b){for(int i=0;i<16;i++)o[i]=a[i]-b[i];}
static void ub_ed_mul(ub_ed_gf o,const ub_ed_gf a,const ub_ed_gf b){
 int64_t t[31];int i,j;
 for(i=0;i<31;i++)t[i]=0;
 for(i=0;i<16;i++)for(j=0;j<16;j++)t[i+j]+=a[i]*b[j];
 for(i=0;i<15;i++)t[i]+=38*t[i+16];
 for(i=0;i<16;i++)o[i]=t[i];
 ub_ed_carry(o);ub_ed_carry(o);
}
static void ub_ed_inverse(ub_ed_gf o,const ub_ed_gf in){
 ub_ed_gf c;int a;
 for(a=0;a<16;a++)c[a]=in[a];
 for(a=253;a>=0;a--){ub_ed_mul(c,c,c);if(a!=2&&a!=4)ub_ed_mul(c,c,in);}
 for(a=0;a<16;a++)o[a]=c[a];
}
static void ub_ed_add(ub_ed_gf p[4],ub_ed_gf q[4]){
 ub_ed_gf a,b,c,d,t,e,f,g,h;
 ub_ed_sub_gf(a,p[1],p[0]);ub_ed_sub_gf(t,q[1],q[0]);ub_ed_mul(a,a,t);
 ub_ed_add_gf(b,p[0],p[1]);ub_ed_add_gf(t,q[0],q[1]);ub_ed_mul(b,b,t);
 ub_ed_mul(c,p[3],q[3]);ub_ed_mul(c,c,ub_ed_d2);
 ub_ed_mul(d,p[2],q[2]);ub_ed_add_gf(d,d,d);
 ub_ed_sub_gf(e,b,a);ub_ed_sub_gf(f,d,c);ub_ed_add_gf(g,d,c);ub_ed_add_gf(h,b,a);
 ub_ed_mul(p[0],e,f);ub_ed_mul(p[1],h,g);ub_ed_mul(p[2],g,f);ub_ed_mul(p[3],e,h);
}
static void ub_ed_cswap(ub_ed_gf p[4],ub_ed_gf q[4],uint8_t b){for(int i=0;i<4;i++)ub_ed_select(p[i],q[i],b);}
static void ub_ed_pack(uint8_t *r,ub_ed_gf p[4]){
 ub_ed_gf tx,ty,zi;
 ub_ed_inverse(zi,p[2]);ub_ed_mul(tx,p[0],zi);ub_ed_mul(ty,p[1],zi);
 ub_ed_pack25519(r,ty);
 r[31]^=(uint8_t)(ub_ed_parity(tx)<<7);
}
static void ub_ed_scalarbase(ub_ed_gf p[4],const uint8_t *s){
 ub_ed_gf q[4];
 ub_ed_set(q[0],ub_ed_x);ub_ed_set(q[1],ub_ed_y);ub_ed_set(q[2],ub_ed_gf1);ub_ed_mul(q[3],ub_ed_x,ub_ed_y);
 ub_ed_set(p[0],ub_ed_gf0);ub_ed_set(p[1],ub_ed_gf1);ub_ed_set(p[2],ub_ed_gf1);ub_ed_set(p[3],ub_ed_gf0);
 for(int i=255;i>=0;--i){
  uint8_t b=(uint8_t)((s[i/8]>>(i&7))&1);
  ub_ed_cswap(p,q,b);ub_ed_add(q,p);ub_ed_add(p,p);ub_ed_cswap(p,q,b);
 }
}
/* pub = the public key RFC 8032 derives from seed. */
static void ub_ed25519_public(const uint8_t seed[32],uint8_t pub[32]){
 uint8_t d[64];ub_ed_gf p[4];struct ub_sha512 h;volatile uint8_t *w=d;
 ub_sha512_init(&h);ub_sha512_update(&h,seed,32);ub_sha512_final(&h,d);
 d[0]&=248;d[31]&=127;d[31]|=64;
 ub_ed_scalarbase(p,d);
 ub_ed_pack(pub,p);
 for(unsigned i=0;i<sizeof d;i++)w[i]=0;
 memset(&h,0,sizeof h);
}
#endif
