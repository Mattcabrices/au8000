/* Native DeepSeek conversation CLI for the AU8000 Linux userspace. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../claude-app/claude-core.h"
#include "../chat-common/control.h"
#define VERSION "0.3.2"
static const char *key_path="/opt/usr/local/au8000/config/deepseek/api-key";
static const char system_prompt[]="You are DeepSeek in a native terminal chat application on the owner's Samsung AU8000. The app runs on ARM32 Linux 4.1.10 alongside Tizen. Help the owner develop a lightweight custom Linux environment. No command or file-editing tools are connected yet: explain proposed changes accurately and do not claim to execute them. Use concise plain text.";
static struct cc_settings settings={"https://api.deepseek.com/anthropic/v1/messages","","deepseek-flash",system_prompt,"","",4096,120,4u<<20};
static struct cc_convo convo;
static struct cc_job job;
static char key[CC_KEY_MAX+1],key_why[256],last_input[1501];
static size_t key_len;
static int key_ready,demo,failed,requests,replies;
static unsigned demo_delay;
static volatile sig_atomic_t stop_flag,interrupt_flag;
static void signal_stop(int s){if(s==SIGINT)interrupt_flag=1;else stop_flag=1;}
static void say(const char *s){fputs(s,stdout);fflush(stdout);chat_observe(s,strlen(s));}
static void safe_text(const char *s,size_t n)
{
 char *ascii=malloc(n+1);if(!ascii){say("[output allocation failed]\n");return;}
 cc_ascii(s,n,ascii,n+1);say(ascii);free(ascii);
}
#include "agent.h"
static pid_t voice_bridge_pid;
static void voice_bridge_start(void)
{
 const char *dll="/opt/usr/local/au8000/voice/0.2/remote-hold-capture.dll";
 if(access(dll,R_OK))return;
 pid_t pid=fork();
 if(!pid){
  setpgid(0,0);prctl(PR_SET_PDEATHSIG,SIGTERM);cc_wipe(key,sizeof key);
  for(int i=3;i<1024;i++)close(i);
  execl("/usr/bin/dotnet","dotnet",dll,"--listen",(char *)NULL);_exit(127);
 }
 if(pid>0){setpgid(pid,pid);voice_bridge_pid=pid;}
}
static void voice_bridge_tick(void)
{
 if(voice_bridge_pid>0){int status;pid_t p=waitpid(voice_bridge_pid,&status,WNOHANG);if(p==voice_bridge_pid){voice_bridge_pid=0;say("VOICE bridge exited; reopen DeepSeek to rearm.\n");}}
}
static void voice_bridge_stop(void)
{
 if(voice_bridge_pid<=0)return;
 kill(-voice_bridge_pid,SIGINT);
 for(int i=0;i<50;i++){pid_t p=waitpid(voice_bridge_pid,NULL,WNOHANG);if(p==voice_bridge_pid||p<0){kill(-voice_bridge_pid,SIGKILL);while(waitpid(-voice_bridge_pid,NULL,WNOHANG)>0){};voice_bridge_pid=0;return;}usleep(10000);}
 kill(-voice_bridge_pid,SIGKILL);while(waitpid(voice_bridge_pid,NULL,0)<0&&errno==EINTR){};voice_bridge_pid=0;
}
static void reload_key(void)
{
 cc_wipe(key,sizeof key);key_len=0;
 if(demo){memcpy(key,"demo",5);key_len=4;key_ready=1;return;}
 key_ready=cc_key_load(key_path,key,sizeof key,&key_len,key_why,sizeof key_why)==CC_KEY_OK;
}
static int demo_exchange(const struct cc_net_request *r,struct cc_net_result *o)
{
 memset(o,0,sizeof *o);if(demo_delay)usleep(demo_delay*1000u);
 const struct cc_net_turn *last=&r->turns[r->turn_count-1];
 char answer[1800];snprintf(answer,sizeof answer,"Demo reply %zu: %.*s",r->turn_count/2+1,(int)last->len,last->data);
 o->text=strdup(answer);o->text_len=strlen(answer);
 o->content=strdup("[{\"type\":\"text\",\"text\":\"demo history\"}]");o->content_len=strlen(o->content);
 snprintf(o->stop_reason,sizeof o->stop_reason,"end_turn");snprintf(o->model,sizeof o->model,"deepseek-demo");
 o->http_status=200;return 0;
}
static int chat_status(char *s,size_t cap)
{return snprintf(s,cap,"provider=deepseek\nmodel=%s\nkey_ready=%d\ndemo=%d\nagent=%d\nbusy=%d\nturns=%d\nrequests=%d\nreplies=%d\nworker_pid=%ld\ncommand_pid=%ld\ntool_calls=%u\nagent_steps=%u\noutput_offset=%llu\n",settings.model,key_ready,demo,agent_enabled,cc_job_active(&job)||agent_active,convo.n,requests,replies,(long)job.pid,(long)agent_pid,agent_tool_total,agent_rounds,(unsigned long long)chat_total);}
static int start_request(void)
{
 if(agent_enabled&&agent_rounds>=agent_max_steps)return -1;
 char why[256];if(cc_job_start(&job,&settings,key,key_len,&convo,why,sizeof why))return -1;
 requests++;if(agent_enabled)agent_rounds++;return 0;
}
static int chat_submit_text(const char *s,size_t n)
{
 if(cc_job_active(&job)||agent_active)return APPCTL_BUSY;
 if(!key_ready){say("No DeepSeek API key configured. Install it privately, then /reload-key.\n");return APPCTL_DENIED;}
 if(!n||n>1500||memchr(s,0,n))return APPCTL_BAD_PAYLOAD;
 int nonblank=0;for(size_t i=0;i<n;i++){if((unsigned char)s[i]<32&&s[i]!='\n'&&s[i]!='\t')return APPCTL_BAD_PAYLOAD;if(s[i]!=' '&&s[i]!='\t'&&s[i]!='\n')nonblank=1;}
 if(!nonblank)return APPCTL_BAD_PAYLOAD;
 if(agent_enabled){agent_base_n=convo.n;agent_rounds=agent_tool_total=agent_seen_n=0;agent_deadline=cc_now_ms()+(uint64_t)agent_turn_seconds*1000u;}
 if(cc_convo_add(&convo,CC_ROLE_USER,s,n,NULL)){say("Conversation full. Use /new.\n");return APPCTL_TOO_LARGE;}
 if(start_request()){cc_convo_pop(&convo);say("Could not start request.\n");return APPCTL_INTERNAL;}
 memmove(last_input,s,n);last_input[n]=0;if(agent_enabled)agent_active=1;say("You: ");safe_text(s,n);say("\nDeepSeek is replying...\n");return APPCTL_OK;
}
static void chat_cancel(void)
{
 if(agent_active){agent_abort("Agent cancelled. Completed file edits remain; no automatic retry.");return;}
 if(!cc_job_active(&job))return;
 cc_job_cancel(&job,NULL);cc_convo_pop(&convo);failed=1;
 say("Request cancelled. /retry resends the last message.\n");
}
static int chat_action(const char *id)
{
 if(!strcmp(id,"quit-now")){stop_flag=1;return APPCTL_OK;}
 if(!strcmp(id,"new")){chat_cancel();cc_convo_clear(&convo);last_input[0]=0;say("New conversation.\n");return APPCTL_OK;}
 if(!strcmp(id,"reload-key")){if(cc_job_active(&job)||agent_active)return APPCTL_BUSY;reload_key();say(key_ready?"API key loaded.\n":"API key unavailable.\n");return key_ready?APPCTL_OK:APPCTL_DENIED;}
 if(!strcmp(id,"retry"))return last_input[0]?chat_submit_text(last_input,strlen(last_input)):APPCTL_BAD_PAYLOAD;
 return APPCTL_UNKNOWN_APP;
}
static void receive_reply(void)
{
 struct cc_reply r;if(!cc_job_poll(&job,&r))return;
 if(r.status||!strcmp(r.stop_reason,"refusal")){
  if(agent_active){char reason[320];cc_reply_explain(&r,reason,sizeof reason);agent_abort(reason);cc_reply_free(&r);return;}
  cc_convo_pop(&convo);char why[320];cc_reply_explain(&r,why,sizeof why);
  say("Request failed: ");safe_text(why,strlen(why));say("\nUse /retry or enter another message.\n");failed=1;
 }else if(cc_convo_add(&convo,CC_ROLE_ASSISTANT,r.content,r.content_len,r.text)){
  if(agent_active)agent_abort("Reply exceeds conversation capacity; completed edits remain.");
  else cc_convo_pop(&convo);say("Reply exceeds conversation capacity; use /new.\n");failed=1;
 }else if(agent_enabled&&!strcmp(r.stop_reason,"tool_use")){
  if(r.text_len){say("DeepSeek: ");safe_text(r.text,r.text_len);say("\n");}
  if(agent_stage(r.content,r.content_len))agent_abort("Invalid, duplicate or excessive tool calls; none from this batch executed.");
 }else{
  agent_active=0;replies++;say("DeepSeek: ");safe_text(r.text,r.text_len);say("\n");
  if(!strcmp(r.stop_reason,"max_tokens"))say("[Reply reached output limit. Ask to continue.]\n");
  failed=0;
 }
 cc_reply_free(&r);
}
static void line(const char *s)
{
 if(!strcmp(s,"/quit")){stop_flag=1;return;}
 if(!strcmp(s,"/cancel")){chat_cancel();return;}
 if(!strcmp(s,"/help")){say("/help /status /new /retry /reload-key /cancel /quit\nAgent tools: files, search, exact edits, system inspection, shell and jobs. Use --chat to disable tools.\nPC text uses this app's control socket. Hold the remote Mic button for dictation.\n");return;}
 if(!strcmp(s,"/status")){char status[1024];chat_status(status,sizeof status);say(status);return;}
 if(s[0]=='/'&&!strchr(s,' ')){chat_action(s+1);return;}
 int rc=chat_submit_text(s,strlen(s));if(rc==APPCTL_BUSY)say("Busy: message not sent; /cancel stops the request.\n");
}
static int number(const char *s,unsigned low,unsigned high,unsigned *out)
{char *end;errno=0;unsigned long n=strtoul(s,&end,10);if(errno||!*s||*end||n<low||n>high)return -1;*out=(unsigned)n;return 0;}
int main(int argc,char **argv)
{
 const char *control="auto",*once=NULL;unsigned max_seconds=0;int no_stdin=0,check_key=0;
 for(int i=1;i<argc;i++){
  const char *a=argv[i];int more=i+1<argc;
  if(!strcmp(a,"--help")){puts("deepseek-cli: native TV agent/chat. --agent --chat --workspace PATH --max-steps N(1-128) --turn-seconds N(30-3600, default 600) --demo --control PATH|auto|none --no-stdin --once TEXT --key-file FILE --check-key --api-url HTTPS_URL --ca-file FILE --model MODEL --timeout SEC --max-seconds SEC --max-tokens N");return 0;}
  else if(!strcmp(a,"--version")){puts("deepseek-cli " VERSION);return 0;}
  else if(!strcmp(a,"--agent"))agent_enabled=1;
  else if(!strcmp(a,"--chat"))agent_enabled=0;
  else if(!strcmp(a,"--workspace")&&more)agent_workspace=argv[++i];
  else if(!strcmp(a,"--max-steps")&&more){if(number(argv[++i],1,128,&agent_max_steps))return 2;}
  else if(!strcmp(a,"--turn-seconds")&&more){if(number(argv[++i],30,3600,&agent_turn_seconds))return 2;}
  else if(!strcmp(a,"--demo"))demo=1;
  else if(!strcmp(a,"--no-stdin"))no_stdin=1;
  else if(!strcmp(a,"--check-key"))check_key=1;
  else if(!strcmp(a,"--control")&&more)control=argv[++i];
  else if(!strcmp(a,"--once")&&more)once=argv[++i];
  else if(!strcmp(a,"--key-file")&&more)key_path=argv[++i];
  else if(!strcmp(a,"--ca-file")&&more)settings.ca_file=argv[++i];
  else if(!strcmp(a,"--api-url")&&more){settings.url=argv[++i];if(strncmp(settings.url,"https://",8))return 2;}
  else if(!strcmp(a,"--model")&&more){settings.model=argv[++i];if(!*settings.model||strlen(settings.model)>63)return 2;}
  else if(!strcmp(a,"--timeout")&&more){if(number(argv[++i],1,600,&settings.timeout_s))return 2;}
  else if(!strcmp(a,"--max-tokens")&&more){if(number(argv[++i],256,64000,&settings.max_tokens))return 2;}
  else if(!strcmp(a,"--max-seconds")&&more){if(number(argv[++i],0,86400,&max_seconds))return 2;}
  else if(!strcmp(a,"--demo-delay-ms")&&more){if(number(argv[++i],0,60000,&demo_delay))return 2;}
  else {fprintf(stderr,"Unknown/incomplete option: %s\n",a);return 2;}
 }
 reload_key();if(check_key){printf("KEY_%s\n",key_ready?"OK":"UNAVAILABLE");cc_wipe(key,sizeof key);return key_ready?0:2;}
 if(agent_init()){cc_wipe(key,sizeof key);return 2;}
 if(agent_enabled)settings.system=agent_system;
 if(demo)cc_exchange=demo_exchange;
 if(once)control="none";
 if(chat_control_start("deepseek",control)){agent_close();cc_wipe(key,sizeof key);return 2;}
 struct sigaction sa={0};sa.sa_handler=signal_stop;sigemptyset(&sa.sa_mask);
 sigaction(SIGINT,&sa,NULL);sigaction(SIGTERM,&sa,NULL);sigaction(SIGHUP,&sa,NULL);signal(SIGPIPE,SIG_IGN);
 say("\n"
 "       .------------------------.\n"
 "       |        Ni Hao!         |\n"
 "       |  I brought the bytes.  |\n"
 "       '------------------------'\n"
 "               \\  ^__^\n"
 "                \\ (oo)\\_______\n"
 "                   (__)\\       )/\\\n"
 "                       ||----w |\n"
 "                       ||     ||\n\n");
 say("DeepSeek CLI " VERSION "\n");if(demo)say("DEMO: no API calls.\n");
 if(agent_enabled){say("AGENT: coding tools, shell and background jobs.\nWorkspace: ");say(agent_workspace);say("\n");}
 say("Type a message, or /help. No on-screen keyboard.\n");
 if(!key_ready)say("DeepSeek API key is not configured.\n");
 int eof=no_stdin;char input[1501];size_t used=0;int discard=0;uint64_t deadline=cc_now_ms()+(uint64_t)max_seconds*1000u;
 if(!once&&!demo&&strcmp(control,"none"))voice_bridge_start();
 if(once){if(chat_submit_text(once,strlen(once))!=APPCTL_OK)failed=1;}
 while(!stop_flag&&(!max_seconds||cc_now_ms()<deadline)){
  chat_control_tick();voice_bridge_tick();coding_jobs_tick();
  if(interrupt_flag){interrupt_flag=0;chat_cancel();used=0;discard=0;}
  if(cc_job_active(&job))receive_reply();
  agent_tick();
  if(once&&!cc_job_active(&job)&&!agent_active)break;
  if(!no_stdin&&eof&&!cc_job_active(&job)&&!agent_active)break;
  struct pollfd fds[1]={{STDIN_FILENO,POLLIN|POLLHUP,0}};int ready=poll(fds,(!no_stdin&&!eof)?1:0,20);
  if(ready>0&&(fds[0].revents&(POLLIN|POLLHUP))){
   char buf[256];ssize_t n=read(STDIN_FILENO,buf,sizeof buf);
   if(!n){eof=1;if(used&&!discard){input[used]=0;line(input);used=0;}}
   else if(n>0)for(ssize_t i=0;i<n;i++){
    if(buf[i]=='\n'){if(discard)say("Input rejected: invalid or over 1500 bytes.\n");else if(used){input[used]=0;line(input);}used=0;discard=0;}
    else if(buf[i]!='\r'){if(!buf[i]||used==1500)discard=1;else if(!discard)input[used++]=buf[i];}
   }
  }
 }
 chat_cancel();voice_bridge_stop();agent_close();chat_control_stop();cc_convo_clear(&convo);cc_wipe(key,sizeof key);
 return once&&failed?1:0;
}
