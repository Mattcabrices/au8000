/* Coding tools: workspace file operations and account-authority shell jobs. */
#ifndef AU_CODING_TOOLS_H
#define AU_CODING_TOOLS_H
struct coding_process {pid_t pid;int pipe,status,reaped,timeout,truncated;uint64_t deadline;size_t n;char output[16640];};
struct coding_job {unsigned id;int used,finished,cancelled,bad;struct coding_process p;};
static struct coding_job coding_jobs[4];static unsigned coding_serial;
static void coding_save(struct coding_process *p){p->pid=agent_pid;p->pipe=agent_pipe;p->status=agent_wait_status;p->reaped=agent_reaped;p->timeout=agent_timeout;p->truncated=agent_truncated;p->deadline=agent_command_deadline;p->n=agent_output_n;memcpy(p->output,agent_output,sizeof p->output);}
static void coding_load(const struct coding_process *p){agent_pid=p->pid;agent_pipe=p->pipe;agent_wait_status=p->status;agent_reaped=p->reaped;agent_timeout=p->timeout;agent_truncated=p->truncated;agent_command_deadline=p->deadline;agent_output_n=p->n;memcpy(agent_output,p->output,sizeof p->output);}
static int coding_shell_start(const struct ds_tool *c,char *out,size_t cap)
{
 char script[20000];const char *body=c->text;int inspect=!strcmp(c->name,"system_info");
 if(inspect){
  if(!strcmp(c->program,"kernel"))body="uname -a; cat /proc/version";
  else if(!strcmp(c->program,"memory"))body="cat /proc/meminfo; cat /proc/vmstat";
  else if(!strcmp(c->program,"processes"))body="ps -eo pid,ppid,stat,comm,rss";
  else if(!strcmp(c->program,"devices"))body="cat /proc/bus/input/devices; cat /proc/asound/cards; cat /proc/modules; ls /sys/class/net";
  else if(!strcmp(c->program,"services"))body="systemctl list-units --type=service --all --plain --no-pager --no-legend | awk 'NR<=100 {print $1,$2,$3,$4} END {print \"[units=\" NR \" shown=\" (NR<100?NR:100) \"]\"}'";
  else if(!strcmp(c->program,"service")&&*c->path){
   for(const char *s=c->path;*s;s++)if(!strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:@-",*s)){snprintf(out,cap,"Invalid unit identifier.");return -1;}
   if(c->path[0]=='-'){snprintf(out,cap,"Invalid unit identifier.");return -1;}
   snprintf(script,sizeof script,"systemctl show '%s' --no-pager -p Id -p LoadState -p ActiveState -p SubState -p MainPID -p Requires -p Wants -p After -p Restart -p UnitFileState",c->path);body=script;
  }else{snprintf(out,cap,"Unknown system topic.");return -1;}
 }
 if(!body||!*body){snprintf(out,cap,"Shell text is required.");return -1;}
 int dir=inspect?dup(agent_root):(*c->path=='/'?open(c->path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC):agent_dir(c->path));
 if(dir<0){snprintf(out,cap,"Cannot open working directory: %s",strerror(errno));return -1;}
 int input=open("/dev/null",O_RDONLY|O_CLOEXEC);
 if(*c->input){char tmp[80];snprintf(tmp,sizeof tmp,".stdin-%ld-%llu",(long)getpid(),(unsigned long long)cc_now_ms());if(input>=0)close(input);input=openat(agent_root,tmp,O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC,0600);if(input>=0){unlinkat(agent_root,tmp,0);size_t n=strlen(c->input),used=0;while(used<n){ssize_t w=write(input,c->input+used,n-used);if(w<0&&errno==EINTR)continue;if(w<=0)break;used+=w;}if(used!=n||lseek(input,0,SEEK_SET)<0){close(input);input=-1;}}}
 int fds[2];if(input<0||pipe2(fds,O_CLOEXEC)){if(input>=0)close(input);close(dir);snprintf(out,cap,"Cannot prepare shell streams.");return -1;}
 fflush(NULL);pid_t pid=fork();
 if(!pid){setpgid(0,0);signal(SIGINT,SIG_DFL);signal(SIGTERM,SIG_DFL);signal(SIGHUP,SIG_DFL);cc_wipe(key,sizeof key);if(fchdir(dir))_exit(126);dup2(input,0);dup2(fds[1],1);dup2(fds[1],2);for(int fd=3;fd<1024;fd++)close(fd);
  const char *loader=getenv("AU8000_LOADER");if(!loader)loader="/opt/usr/local/au8000/releases/0.16-7b7d20dde3dd/runtime/elf-run.dll";
  const char *bb="/opt/usr/local/au8000/releases/0.16-7b7d20dde3dd/bin/busybox.static";
  if(access(loader,R_OK)==0&&access(bb,R_OK)==0){char full[22000];snprintf(full,sizeof full,"au_exec(){ /usr/bin/dotnet \"$AU8000_LOADER\" \"$@\"; }; au_bb(){ /usr/bin/dotnet \"$AU8000_LOADER\" \"$AU8000_BUSYBOX\" \"$@\"; };\n%s",body);setenv("AU8000_LOADER",loader,1);setenv("AU8000_BUSYBOX",bb,1);setenv("DOTNET_SYSTEM_GLOBALIZATION_INVARIANT","1",1);execl("/usr/bin/dotnet","dotnet",loader,bb,"sh","-c",full,(char *)NULL);}
  else execl("/bin/sh","sh","-c",body,(char *)NULL);_exit(127);
 }
 close(dir);close(input);close(fds[1]);if(pid<0){close(fds[0]);snprintf(out,cap,"Cannot fork shell.");return -1;}
 setpgid(pid,pid);agent_pid=pid;agent_pipe=fds[0];fcntl(agent_pipe,F_SETFL,fcntl(agent_pipe,F_GETFL)|O_NONBLOCK);agent_reaped=agent_timeout=agent_truncated=agent_wait_status=0;agent_output_n=0;agent_output[0]=0;agent_command_deadline=cc_now_ms()+c->timeout_ms;return 0;
}
static void coding_jobs_tick(void){struct coding_process saved;coding_save(&saved);for(unsigned i=0;i<4;i++){struct coding_job *j=&coding_jobs[i];if(j->used&&!j->finished){coding_load(&j->p);if(agent_command_tick(&j->bad))j->finished=1;coding_save(&j->p);}}coding_load(&saved);}
static void coding_jobs_close(void){struct coding_process saved;coding_save(&saved);for(unsigned i=0;i<4;i++)if(coding_jobs[i].used&&!coding_jobs[i].finished){coding_load(&coding_jobs[i].p);agent_stop_command();coding_jobs[i].finished=1;}coding_load(&saved);}
static int coding_edit(const struct ds_tool *c,char *out,size_t cap){
 int fd=agent_file(c->path);struct stat st;if(fd<0||fstat(fd,&st)||st.st_size<0||st.st_size>1048576){if(fd>=0)close(fd);snprintf(out,cap,"Edit requires a regular workspace file <=1MiB.");return 1;}
 size_t n=(size_t)st.st_size,used=0;char *data=malloc(n+1);if(!data){close(fd);return 1;}while(used<n){ssize_t r=read(fd,data+used,n-used);if(r<0&&errno==EINTR)continue;if(r<=0)break;used+=r;}close(fd);data[used]=0;
 size_t old=strlen(c->old_text);char *hit=old?strstr(data,c->old_text):NULL;
 if(used!=n||memchr(data,0,n)||!deepseek_utf8_valid(data,n)||!hit||strstr(hit+1,c->old_text)||!c->text||n-old+c->text_len>1048576){free(data);snprintf(out,cap,"Edit rejected: valid UTF-8 and exactly one nonempty old_text match required; result <=1MiB.");return 1;}
 char leaf[256],tmp[80];int parent=agent_parent(c->path,leaf);snprintf(tmp,sizeof tmp,".edit-%ld-%llu",(long)getpid(),(unsigned long long)cc_now_ms());int dest=parent<0?-1:openat(parent,tmp,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);int bad=dest<0;
 const char *parts[3]={data,c->text,hit+old};size_t sizes[3]={(size_t)(hit-data),c->text_len,n-(size_t)(hit-data)-old};
 if(dest>=0){for(int k=0;k<3&&!bad;k++){size_t off=0;while(off<sizes[k]){ssize_t w=write(dest,parts[k]+off,sizes[k]-off);if(w<0&&errno==EINTR)continue;if(w<=0){bad=1;break;}off+=w;}}if(fchmod(dest,st.st_mode&0777)||fsync(dest))bad=1;close(dest);if(!bad&&renameat(parent,tmp,parent,leaf))bad=1;if(bad)unlinkat(parent,tmp,0);}if(parent>=0)close(parent);free(data);snprintf(out,cap,bad?"Atomic edit failed.":"Edited exactly one match; preserved file permissions.");return bad;
}
struct coding_search {const struct ds_tool *c;char *out;size_t cap,n,bytes;unsigned entries;uint64_t end;int truncated;};
static void coding_walk(int fd,const char *prefix,unsigned depth,struct coding_search *s){
 DIR *d=fdopendir(fd);if(!d){close(fd);return;}struct dirent *e;
 while((e=readdir(d))){if(!strcmp(e->d_name,".")||!strcmp(e->d_name,"..")||!strcmp(e->d_name,".git"))continue;
  if(++s->entries>4096||depth>32||s->bytes>8388608||cc_now_ms()>s->end||s->n+600>=s->cap){s->truncated=1;break;}
  char path[256];if(snprintf(path,sizeof path,"%s%s%s",prefix,*prefix?"/":"",e->d_name)>=(int)sizeof path){s->truncated=1;continue;}if(!deepseek_utf8_valid(path,strlen(path)))continue;struct stat st;if(fstatat(dirfd(d),e->d_name,&st,AT_SYMLINK_NOFOLLOW))continue;
  if(S_ISDIR(st.st_mode)){int child=openat(dirfd(d),e->d_name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(child>=0)coding_walk(child,path,depth+1,s);}
  else if(S_ISREG(st.st_mode)&&st.st_nlink==1){if(!strcmp(s->c->name,"find_files")){if(!fnmatch(s->c->text,e->d_name,0))s->n+=(size_t)snprintf(s->out+s->n,s->cap-s->n,"%s\n",path);}
   else if(st.st_size>=0&&st.st_size<=1048576){int f=openat(dirfd(d),e->d_name,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);if(f<0)continue;char *b=malloc((size_t)st.st_size+1);if(!b){close(f);continue;}ssize_t n=read(f,b,(size_t)st.st_size);close(f);if(n>=0){b[n]=0;s->bytes+=(size_t)n;if(!memchr(b,0,(size_t)n)&&deepseek_utf8_valid(b,(size_t)n)){unsigned line=1;char *p=b,*hit;while((hit=strstr(p,s->c->text))){for(char *q=p;q<hit;q++)if(*q=='\n')line++;size_t excerpt=strcspn(hit,"\n");if(excerpt>160)excerpt=160;while(excerpt&&!deepseek_utf8_valid(hit,excerpt))excerpt--;s->n+=(size_t)snprintf(s->out+s->n,s->cap-s->n,"%s:%u: %.*s\n",path,line,(int)excerpt,hit);if(s->n+600>=s->cap){s->truncated=1;break;}p=hit+1;}}}free(b);}
  }
 }closedir(d);
}
static int coding_tool(const struct ds_tool *c,char *out,size_t cap){
 if(!strcmp(c->name,"edit_file"))return coding_edit(c,out,cap);
 if(!strcmp(c->name,"find_files")||!strcmp(c->name,"search_files")){if(!c->text||!*c->text){snprintf(out,cap,"A nonempty search text/glob is required.");return 1;}int dir=agent_dir(c->path);if(dir<0){snprintf(out,cap,"Cannot open workspace search directory.");return 1;}struct coding_search s={c,out,cap,0,0,0,cc_now_ms()+1000,0};out[0]=0;coding_walk(dir,!strcmp(c->path,".")?"":c->path,0,&s);snprintf(out+s.n,cap-s.n,"[entries=%u bytes=%zu truncated=%d]",s.entries,s.bytes,s.truncated);return 0;}
 if(!strcmp(c->name,"start_job")){struct coding_job *j=NULL;for(unsigned i=0;i<4;i++)if(!coding_jobs[i].used||coding_jobs[i].finished){j=&coding_jobs[i];break;}if(!j){snprintf(out,cap,"All four job slots are running.");return 1;}if(coding_shell_start(c,out,cap))return 1;memset(j,0,sizeof *j);j->used=1;j->id=++coding_serial;coding_save(&j->p);agent_pid=0;agent_pipe=-1;agent_output_n=0;snprintf(out,cap,"job-%u started pid=%ld; read_job checks output; stop_job cancels.",j->id,(long)j->p.pid);return 0;}
 if(!strcmp(c->name,"read_job")||!strcmp(c->name,"stop_job")){char id[32];struct coding_job *j=NULL;for(unsigned i=0;i<4;i++){snprintf(id,sizeof id,"job-%u",coding_jobs[i].id);if(coding_jobs[i].used&&!strcmp(id,c->program)){j=&coding_jobs[i];break;}}if(!j){snprintf(out,cap,"Unknown or expired job identifier.");return 1;}
  if(!strcmp(c->name,"stop_job")&&!j->finished){struct coding_process saved;coding_save(&saved);coding_load(&j->p);agent_stop_command();coding_save(&j->p);coding_load(&saved);j->finished=j->cancelled=1;}
  char clean[16640];size_t len=strnlen(j->p.output,sizeof j->p.output);const char *text=j->p.output;if(!deepseek_utf8_valid(text,len)||memchr(text,0,j->p.n)){cc_ascii(text,len,clean,sizeof clean);text=clean;}snprintf(out,cap,"job-%u state=%s cancelled=%d\n%s",j->id,j->finished?"finished":"running",j->cancelled,text);return j->finished?j->bad:0;}
 return -2;
}
#endif
