/* Sidecar smoke fixture: bounded output, explicit process identities, no hardware. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/wait.h>

static volatile sig_atomic_t stopped;
static void stop(int sig) { stopped=sig; }
static unsigned long long birth(pid_t pid)
{
    char path[64],buf[2048];snprintf(path,sizeof path,"/proc/%ld/stat",(long)pid);
    FILE *f=fopen(path,"r");if(!f)return 0;
    if(!fgets(buf,sizeof buf,f)){fclose(f);return 0;}fclose(f);
    char *p=strrchr(buf,')');if(!p)return 0;
    char *save,*t=strtok_r(p+2," ",&save);
    for(int field=3;t;field++,t=strtok_r(NULL," ",&save))
        if(field==22)return strtoull(t,NULL,10);
    return 0;
}
static int identity(const char *file,const char *role)
{
    char line[256];
    int n=snprintf(line,sizeof line,"%ld %ld %llu %s\n",
        (long)getpid(),(long)getpgrp(),birth(getpid()),role);
    int fd=open(file,O_WRONLY|O_CREAT|O_APPEND|O_CLOEXEC,0600);if(fd<0)return -1;
    int ok=write(fd,line,(size_t)n)==n;close(fd);
    printf("FIXTURE role=%s pid=%ld ppid=%ld pgid=%ld\n",role,
        (long)getpid(),(long)getppid(),(long)getpgrp());fflush(stdout);
    return ok?0:-1;
}
int main(int argc,char **argv)
{
    if(argc!=3)return 2;
    if(identity(argv[2],"leader"))return 4;
    if(!strcmp(argv[1],"success")){puts("FIXTURE_OK");return 0;}
    if(!strcmp(argv[1],"fail")){puts("FIXTURE_FAIL code=3");return 3;}
    if(!strcmp(argv[1],"hold")){
        struct sigaction sa={0};sa.sa_handler=stop;sigemptyset(&sa.sa_mask);
        sigaction(SIGTERM,&sa,NULL);sigaction(SIGINT,&sa,NULL);
        puts("FIXTURE_READY");fflush(stdout);
        while(!stopped){struct timespec t={0,20000000};nanosleep(&t,NULL);}
        printf("FIXTURE_SIGNAL sig=%d\n",(int)stopped);return 0;
    }
    if(!strcmp(argv[1],"orphan")){
        int ready[2];if(pipe(ready))return 5;
        pid_t child=fork();if(child<0)return 6;
        if(!child){
            close(ready[0]);signal(SIGTERM,SIG_IGN);
            if(identity(argv[2],"descendant"))_exit(7);
            if(write(ready[1],"R",1)!=1)_exit(8);
            close(ready[1]);for(;;)pause();
        }
        close(ready[1]);char c=0;
        int ok=read(ready[0],&c,1)==1&&c=='R';close(ready[0]);
        if(!ok){kill(child,SIGKILL);waitpid(child,NULL,0);return 9;}
        puts("FIXTURE_PARENT_EXIT");return 0;
    }
    return 2;
}
