/* Shared direct-to-chat control. AUC1 text is sent to the app, never its shell. */
#ifndef CHAT_CONTROL_H
#define CHAT_CONTROL_H
#include "../app-control/appctl.h"
#include <stdlib.h>
static int chat_submit_text(const char *,size_t);
static int chat_action(const char *);
static int chat_status(char *,size_t);
static void chat_cancel(void);
static unsigned char chat_ring[65536];
static uint64_t chat_total,chat_quit_at;
static char chat_auto_dir[108];
static int chat_own_dir;
static void chat_observe(const char *s,size_t n)
{for(size_t i=0;i<n;i++)chat_ring[(chat_total+i)%sizeof chat_ring]=(unsigned char)s[i];chat_total+=n;}
static void chat_wr64(unsigned char *p,uint64_t n){appctl_wr32(p,(uint32_t)n);appctl_wr32(p+4,(uint32_t)(n>>32));}
static uint64_t chat_rd64(const unsigned char *p){return appctl_rd32(p)|((uint64_t)appctl_rd32(p+4)<<32);}
static int appctl_dispatch(uint32_t op,uint32_t flags,const unsigned char *p,uint32_t n,struct appctl_reply *r)
{
 r->result=APPCTL_BAD_PAYLOAD;r->len=0;if(flags)return 0;
 if(op==APPCTL_OP_STATUS&&!n){int k=chat_status((char *)r->data,4096);r->len=k>0?(uint32_t)k:0;r->result=APPCTL_OK;return 0;}
 if(op==APPCTL_OP_SUBMIT){
  if(!n||n>1500||memchr(p,0,n))return 0;
  char text[1501];memcpy(text,p,n);text[n]=0;
  r->result=(uint32_t)chat_submit_text(text,n);return r->result==APPCTL_OK;
 }
 if(op==APPCTL_OP_INTERRUPT&&!n){chat_cancel();r->result=APPCTL_OK;return 1;}
 if(op==APPCTL_OP_OPEN&&n&&n<32&&!memchr(p,0,n)){
  char id[32];memcpy(id,p,n);id[n]=0;
  if(!strcmp(id,"quit")){chat_quit_at=cc_now_ms()+100;r->result=APPCTL_OK;}
  else r->result=(uint32_t)chat_action(id);
  return 1;
 }
 if(op==APPCTL_OP_OUTPUT&&n==12){
  uint64_t oldest=chat_total>sizeof chat_ring?chat_total-sizeof chat_ring:0;
  uint64_t start=chat_rd64(p);if(start>chat_total)return 0;
  int lost=start<oldest;if(lost)start=oldest;
  uint32_t max=appctl_rd32(p+8);if(!max||max>APPCTL_MAX_REPLY-24)max=APPCTL_MAX_REPLY-24;
  uint64_t end=chat_total;if(end-start>max)end=start+max;
  chat_wr64(r->data,start);chat_wr64(r->data+8,end);appctl_wr32(r->data+16,(lost?1u:0u)|(end<chat_total?2u:0u));appctl_wr32(r->data+20,0);
  for(uint64_t i=start;i<end;i++)r->data[24+i-start]=chat_ring[i%sizeof chat_ring];
  r->len=24+(uint32_t)(end-start);r->result=APPCTL_OK;return 0;
 }
 r->result=APPCTL_BAD_OP;return 0;
}
static int chat_control_start(const char *provider,const char *path)
{
 if(path&&!strcmp(path,"none"))return 0;
 char automatic[108],why[256];
 if(!path||!strcmp(path,"auto")){
  snprintf(chat_auto_dir,sizeof chat_auto_dir,"/tmp/au8000-%s-%lu",provider,(unsigned long)geteuid());
  if(!mkdir(chat_auto_dir,0700))chat_own_dir=1;else if(errno!=EEXIST){perror("chat directory");return -1;}
  snprintf(automatic,sizeof automatic,"%s/control",chat_auto_dir);path=automatic;
 }
 if(appctl_start(path,why,sizeof why)){fprintf(stderr,"CHAT_CONTROL_ERROR %s\n",why);if(chat_own_dir)rmdir(chat_auto_dir);chat_own_dir=0;return -1;}
 printf("CHAT_CONTROL_SOCKET %s\n",path);fflush(stdout);return 0;
}
static int chat_control_tick(void)
{
 struct pollfd fds[5];int n=appctl_poll_fds(fds,5);if(n)poll(fds,(nfds_t)n,0);
 int changed=appctl_tick();
 if(chat_quit_at&&cc_now_ms()>=chat_quit_at){chat_quit_at=0;chat_action("quit-now");}
 return changed;
}
static void chat_control_stop(void)
{appctl_stop();if(chat_own_dir)rmdir(chat_auto_dir);chat_own_dir=0;}
#endif
