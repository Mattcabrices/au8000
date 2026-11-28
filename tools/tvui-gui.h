/* Supervise a separate GUI app; its lifecycle does not depend on PTY job timing. */
#ifndef TVUI_GUI_H
#define TVUI_GUI_H
static int gui_output_fd=-1;
static int gui_cancelled;
static uint64_t gui_cancel_until;
/* Back on the launcher while an app has not taken focus: stop it (gui_tick reaps). */
static void gui_cancel(void)
{
    if(!gui_child || gui_cancelled) return;
    gui_cancelled=1;
    struct timespec now;clock_gettime(CLOCK_MONOTONIC,&now);
    gui_cancel_until=(uint64_t)now.tv_sec*1000u+(uint64_t)now.tv_nsec/1000000u+500u;
    kill(-gui_child,SIGTERM);kill(gui_child,SIGTERM);
    snprintf(app_notice,sizeof app_notice,"Closing app...");
    dirty=1;
}
static void gui_drain(void)
{
    if(gui_output_fd<0) return;
    char data[1024];size_t total=0;
    while(total<16384) {
        ssize_t n=read(gui_output_fd,data,sizeof data);
        if(n>0) { appctl_tvui_observe(data,(size_t)n);total+=(size_t)n; }
        else if(!n) { close(gui_output_fd);gui_output_fd=-1;break; }
        else if(errno==EINTR) continue;
        else if(errno==EAGAIN || errno==EWOULDBLOCK) break;
        else { close(gui_output_fd);gui_output_fd=-1;break; }
    }
}
static int gui_start(const char *command,const char *id,const char *label)
{
    if(gui_child) { snprintf(app_notice,sizeof app_notice,"An app is already running.");return 0; }
    int output[2];
    if(pipe(output)) { snprintf(app_notice,sizeof app_notice,"Could not open app output.");return 0; }
    fcntl(output[0],F_SETFD,FD_CLOEXEC);fcntl(output[1],F_SETFD,FD_CLOEXEC);
    pid_t child=fork();
    if(child==0) {
        setpgid(0,0);
        close(output[0]);dup2(output[1],1);dup2(output[1],2);close(output[1]);
        int sink=open("/dev/null",O_RDONLY);
        if(sink>=0) { dup2(sink,0);if(sink>2)close(sink); }
        execl("/bin/sh","sh","-c",command,(char *)NULL);_exit(127);
    }
    close(output[1]);
    if(child<0) { close(output[0]);snprintf(app_notice,sizeof app_notice,"Could not start app.");return 0; }
    setpgid(child,child);
    gui_child=child;gui_output_fd=output[0];
    fcntl(gui_output_fd,F_SETFL,fcntl(gui_output_fd,F_GETFL)|O_NONBLOCK);
    snprintf(gui_app_id,sizeof gui_app_id,"%s",id);
    gui_have_status=0;gui_cancelled=0;gui_cancel_until=0;gui_trigger_until=0;gui_trigger_key=key_dispatch_code;
    direct_yield_to_gui();
    if(term_is_active()) terminal_leave();
    snprintf(app_notice,sizeof app_notice,"%s is running. Back returns to Apps.",label);
    panel=4;dirty=1;
    return 1;
}
static int gui_tick(void)
{
    if(!gui_child) return 0;
    if(gui_cancelled && gui_cancel_until) {
        struct timespec now;clock_gettime(CLOCK_MONOTONIC,&now);
        uint64_t ms=(uint64_t)now.tv_sec*1000u+(uint64_t)now.tv_nsec/1000000u;
        if(ms>=gui_cancel_until) {
            kill(-gui_child,SIGKILL);kill(gui_child,SIGKILL);gui_cancel_until=0;
        }
    }
    gui_drain();
    int status=0;pid_t result=waitpid(gui_child,&status,WNOHANG);
    if(!result || (result<0 && errno==EINTR))return 0;
    gui_drain();
    if(gui_output_fd>=0) { close(gui_output_fd);gui_output_fd=-1; }
    gui_child=0;
    gui_have_status=result>0;
    gui_last_status=result>0 ? (WIFEXITED(status) ? WEXITSTATUS(status) :
                        WIFSIGNALED(status) ? 128+WTERMSIG(status) : 255) : 255;
    /* A normal app close must not swallow the next Enter. A failed startup
     * can still have its original mirrored launch press queued: suppress it
     * until release, focus enter, or a bounded 200ms grace period. */
    if(gui_last_status && !gui_cancelled && gui_trigger_key) {
        struct timespec now;clock_gettime(CLOCK_MONOTONIC,&now);
        gui_trigger_until=(uint64_t)now.tv_sec*1000u+(uint64_t)now.tv_nsec/1000000u+200u;
    } else {gui_trigger_key=0;gui_trigger_until=0;}
    if(gui_cancelled)
        snprintf(app_notice,sizeof app_notice,"App closed before it took input.");
    else if(gui_last_status==0)
        snprintf(app_notice,sizeof app_notice,"App closed. Choose another app.");
    else
        snprintf(app_notice,sizeof app_notice,"App could not continue (code %d). Output is available from the PC.",gui_last_status);
    panel=4;dirty=1;
    /* Samsung needs explicit activation when a separate fullscreen surface
     * closes. Standard compositors manage their own focus return. */
    if(id_policy && id_surface && running) {
        struct msg message;m_init(&message,id_policy,2);m_word(&message,id_surface);
        if(m_send(&message,-1)) { protocol_failed=1;running=0; }
    }
    return 1;
}
static void gui_cleanup(void)
{
    if(gui_child) {
        pid_t child=gui_child;int status;
        kill(-child,SIGTERM);kill(child,SIGTERM);
        int reaped=0;
        for(int i=0;i<20;i++) {
            if(waitpid(child,&status,WNOHANG)==child) { reaped=1;break; }
            struct timespec delay={0,10000000};nanosleep(&delay,NULL);
        }
        if(!reaped) { kill(-child,SIGKILL);kill(child,SIGKILL);waitpid(child,&status,0); }
        gui_child=0;
    }
    if(gui_output_fd>=0) { close(gui_output_fd);gui_output_fd=-1; }
    gui_trigger_key=0;gui_trigger_until=0;gui_cancel_until=0;
}
#endif

