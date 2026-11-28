/* Runs only private sidecar/fixture processes; no UI or device operations.
 * Caller pins all binaries and provides an empty, private directory. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#define CAP 65536
static char output[CAP+1];
static const char *directory,*loader,*launcher,*init_bin,*fixture,*demo;
static int failures, checks;
static uint64_t ms(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;}
static void check(const char *name,int ok){checks++;printf("CHECK %s %s\n",name,ok?"PASS":"FAIL");if(!ok)failures++;fflush(stdout);}
static unsigned long long birth(pid_t pid)
{
    char path[64],buf[2048];snprintf(path,sizeof path,"/proc/%ld/stat",(long)pid);
    FILE *f=fopen(path,"r");if(!f)return 0;
    if(!fgets(buf,sizeof buf,f)){fclose(f);return 0;}fclose(f);
    char *p=strrchr(buf,')');if(!p)return 0;char *save,*t=strtok_r(p+2," ",&save);
    for(int i=3;t;i++,t=strtok_r(NULL," ",&save))if(i==22)return strtoull(t,NULL,10);
    return 0;
}
static int identities(const char *file,int cleanup,int want_groups,int descendants)
{
    FILE *f=fopen(file,"r");if(!f)return 0;
    long pid,pgid,leader=0;unsigned long long start;char role[32];int count=0,live=0,groups=1,desc=0;
    while(fscanf(f,"%ld %ld %llu %31s",&pid,&pgid,&start,role)==4){
        count++;
        if(!strcmp(role,"leader")){leader=pid;if(pgid!=pid)groups=0;}
        else if(!strcmp(role,"descendant")){desc++;if(!leader||pgid!=leader)groups=0;}
        if(pid<=1||pgid<=1||!start){groups=0;continue;}
        if(birth((pid_t)pid)==start){
            live++;
            if(cleanup){
                /* The birth time and still-owned group must both match. */
                if(getpgid((pid_t)pid)==(pid_t)pgid)kill(-(pid_t)pgid,SIGKILL);
                kill((pid_t)pid,SIGKILL);
            }
        }
    }
    fclose(f);
    if(cleanup)return live;
    printf("IDENTITIES file=%s count=%d live=%d groups=%d descendants=%d\n",file,count,live,groups,desc);
    return count>0&&!live&&(!want_groups||groups)&&(!descendants||desc>0);
}
struct result {int code,timed_out,hard_kill,overflow;};
static struct result run_case(const char *name,const char *program,const char *mode,int supervised,int timeout)
{
    char cfg[256],ids[256],log[256];
    snprintf(cfg,sizeof cfg,"%s/%s.conf",directory,name);
    snprintf(ids,sizeof ids,"%s/%s.ids",directory,name);
    snprintf(log,sizeof log,"%s/%s.log",directory,name);
    if(supervised){
        FILE *f=fopen(cfg,"wx");if(!f){perror("config");exit(2);}
        fprintf(f,"log /dev/stderr\nshutdown exit\nshutdown_on_idle 1\nlauncher %s %s\napp smoke %s %s %s\n",launcher,loader,program,mode,ids);
        fclose(f);
    }
    int pipefd[2];if(pipe(pipefd)){perror("pipe");exit(2);}
    pid_t p=fork();if(p<0){perror("fork");exit(2);}
    if(!p){
        if(setpgid(0,0))_exit(125);
        close(pipefd[0]);dup2(pipefd[1],1);dup2(pipefd[1],2);close(pipefd[1]);
        if(supervised)execl(launcher,launcher,loader,init_bin,"--sidecar","--config",cfg,(char *)NULL);
        else if(program==demo)execl(launcher,launcher,loader,program,"--self-test","--sleep-ms","1",(char *)NULL);
        else execl(launcher,launcher,loader,program,mode,ids,(char *)NULL);
        _exit(127);
    }
    close(pipefd[1]);setpgid(p,p);fcntl(pipefd[0],F_SETFL,O_NONBLOCK);
    struct result r={.code=255};uint64_t deadline=ms()+(uint64_t)timeout;size_t used=0;int status=0,done=0,eof=0;
    while(!done||!eof){
        char buf[1024];ssize_t n;
        while((n=read(pipefd[0],buf,sizeof buf))>0){
            size_t room=CAP-used,take=(size_t)n<room?(size_t)n:room;
            memcpy(output+used,buf,take);used+=take;if(take<(size_t)n){r.overflow=1;break;}
        }
        if(!n)eof=1;
        if(!done){
            pid_t got=waitpid(p,&status,WNOHANG);
            if(got==p){done=1;r.code=WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);}
            else if(got<0&&errno!=EINTR){done=1;r.hard_kill=1;}
        }
        if(ms()>=deadline||r.overflow){
            if(!r.timed_out){
                r.timed_out=1;if(!done)kill(p,SIGTERM);else identities(ids,1,0,0);deadline=ms()+8000;
            }else{
                r.hard_kill=1;
                identities(ids,1,0,0);if(!done){kill(-p,SIGKILL);kill(p,SIGKILL);}
                if(!done){
                    for(int i=0;i<100;i++){pid_t got=waitpid(p,&status,WNOHANG);if(got==p){done=1;r.code=WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);break;}usleep(10000);}
                }
                break;
            }
        }
        if(!done||!eof){struct pollfd pollfd={pipefd[0],POLLIN|POLLHUP,0};poll(&pollfd,1,20);}
    }
    close(pipefd[0]);output[used]=0;
    FILE *f=fopen(log,"wx");if(f){fwrite(output,1,used,f);fclose(f);}else failures++;
    printf("CASE %s code=%d timeout=%d hard_kill=%d overflow=%d bytes=%zu\n%s\n",name,r.code,r.timed_out,r.hard_kill,r.overflow,used,output);
    if(program!=demo){
        int clean=identities(ids,0,1,!strcmp(mode,"orphan"));
        check(name,clean);
        if(!clean){identities(ids,1,0,0);for(int i=0;i<100;i++){while(waitpid(-1,NULL,WNOHANG)>0){}usleep(10000);}}
    }
    return r;
}
static int count(const char *s){int n=0;const char *p=output;while((p=strstr(p,s))){n++;p+=strlen(s);}return n;}
int main(int argc,char **argv)
{
    if(argc!=7){fprintf(stderr,"usage: sidecar-smoke DIR LAUNCHER LOADER INIT FIXTURE DEMO\n");return 2;}
    directory=argv[1];launcher=argv[2];loader=argv[3];init_bin=argv[4];fixture=argv[5];demo=argv[6];
    for(int i=1;i<7;i++)if(argv[i][0]!='/'||strlen(argv[i])>120||strpbrk(argv[i]," \t\r\n"))return 2;
    if(prctl(PR_SET_CHILD_SUBREAPER,1)){perror("subreaper");return 2;}
    signal(SIGPIPE,SIG_IGN);setvbuf(stdout,NULL,_IOLBF,0);
    struct result r=run_case("demo-direct",demo,"",0,5000);
    check("loader-demo-output-and-exit",r.code==0&&!r.timed_out&&!r.overflow&&strstr(output,"AU_DEMO_OK"));
    r=run_case("fail-direct",fixture,"fail",0,5000);
    check("loader-preserves-exit3",r.code==3&&!r.timed_out&&!r.hard_kill&&strstr(output,"FIXTURE_FAIL code=3"));
    r=run_case("supervised-success",fixture,"success",1,5000);
    check("sidecar-launch-output-exit",r.code==0&&!r.timed_out&&!r.overflow&&strstr(output,"FIXTURE_OK")&&strstr(output,"app_exit name=smoke")&&strstr(output,"AU_INIT_EXIT"));
    r=run_case("supervised-failure",fixture,"fail",1,8000);
    check("sidecar-restart-exit-accounting",r.code==0&&!r.timed_out&&count("FIXTURE_FAIL code=3")==3&&strstr(output,"app_gave_up name=smoke")&&strstr(output,"code=3"));
    r=run_case("timeout",fixture,"hold",1,2000);
    check("deadline-signal-propagation",r.timed_out&&!r.hard_kill&&r.code==0&&strstr(output,"FIXTURE_READY")&&strstr(output,"FIXTURE_SIGNAL sig=15")&&strstr(output,"AU_INIT_SIGNAL sig=15"));
    r=run_case("descendant",fixture,"orphan",1,10000);
    check("descendant-cleanup",r.code==0&&!r.timed_out&&!r.hard_kill&&strstr(output,"FIXTURE_PARENT_EXIT")&&!strstr(output,"group_cleanup_incomplete"));
    printf("SIDECAR_SMOKE_RESULT checks=%d failures=%d\n",checks,failures);
    return failures?1:0;
}
