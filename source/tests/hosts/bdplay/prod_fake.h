/* The controller's facts for engage as the tests without an engage see them: the producer's
 * sends recorded by the controller's test seam (ub_test_prod, test_prod in controller.c), a STAGE admitted at the next
 * send pass, a COMMIT answered by the test. Include after bdplay_units.h (white box: the same translation unit). */
#ifndef UB_TEST_PROD_FAKE_H
#define UB_TEST_PROD_FAKE_H
void ub_test_prod(int on);
void ub_test_prod_answer(uint32_t ticket,uint8_t state,uint8_t outcome,int32_t result,int32_t detail,int32_t value,const void *body,uint16_t len);
static unsigned prod_seen;
/* the newest SUBMEM send since the last look (prod_mark) that carries bit; its delta, whether it was a COMMIT, its
 * ticket; 0 none */
static int prod_submem(uint32_t bit,struct ub_submem_delta *d,int *commit,uint32_t *ticket){
 int got=0;
 ub_test_ctl_lock();
 for(unsigned k=prod_seen;k<test_prod.n;k++){
  unsigned i=k%UB_TEST_PROD_LOG;struct ub_submem_delta x;
  if(test_prod.m[i].op!=UB_STORE_OP_COMMIT_SUBMEM&&test_prod.m[i].op!=UB_STORE_OP_STAGE_SUBMEM)continue;
  if(ub_submem_delta_get(test_prod.m[i].b+UB_STORE_COMMIT_HDR,(uint16_t)(test_prod.m[i].len-UB_STORE_COMMIT_HDR),&x)||!(x.set&bit))continue;
  if(d)*d=x;
  if(commit)*commit=test_prod.m[i].op==UB_STORE_OP_COMMIT_SUBMEM;
  if(ticket)*ticket=test_prod.m[i].ticket;
  got=1;
 }
 ub_test_ctl_unlock();
 return got;
}
static void prod_mark(void){ub_test_ctl_lock();prod_seen=test_prod.n;ub_test_ctl_unlock();}
/* the newest STAGE_ENC since prod_mark: its delta; 0 none */
static int prod_enc(struct ub_enc_delta *d){
 int got=0;
 ub_test_ctl_lock();
 for(unsigned k=prod_seen;k<test_prod.n;k++){
  unsigned i=k%UB_TEST_PROD_LOG;
  if(test_prod.m[i].op==UB_STORE_OP_STAGE_ENC&&!ub_enc_delta_get(test_prod.m[i].b+UB_STORE_COMMIT_HDR,(uint16_t)(test_prod.m[i].len-UB_STORE_COMMIT_HDR),d))got=1;
 }
 ub_test_ctl_unlock();
 return got;
}
/* the display the newest DISPLAY stage carried since the last look (then marked): its on, -1 none */
static int prod_display(void){
 struct ub_submem_delta d;int r=prod_submem(UB_SUBMEM_DISPLAY,&d,0,0)?d.display:-1;
 prod_mark();return r;
}
/* the store's receipt of the COMMIT with ticket: SAVED on media_gen, or another result with its reason */
static void prod_commit_receipt(uint32_t ticket,int32_t saved,int32_t reason,int32_t media_gen){
 ub_test_prod_answer(ticket,UB_BUS_M_TERMINAL,UB_BUS_O_APPLIED,saved,reason,media_gen,0,0);
}
#endif
