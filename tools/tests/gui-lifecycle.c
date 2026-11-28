/* GUI app lifecycle and queued launch-key behavior against production code. */
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>
static void finish(void)
{
    struct timespec begin,now;clock_gettime(CLOCK_MONOTONIC,&begin);
    while(gui_child) {
        gui_tick();clock_gettime(CLOCK_MONOTONIC,&now);
        assert(now.tv_sec-begin.tv_sec<5);
        struct timespec delay={0,1000000};nanosleep(&delay,NULL);
    }
}
static int descriptors(void)
{
    DIR *d=opendir("/proc/self/fd");assert(d);int count=0;struct dirent *e;
    while((e=readdir(d)))if(strcmp(e->d_name,".") && strcmp(e->d_name,".."))count++;
    closedir(d);return count;
}
int main(void)
{
    int baseline=descriptors();running=1;panel=4;app_focus=0;
    unsigned long long output_before=appctl_out_total;
    key_dispatch_code=28;
    assert(gui_start("printf GUI_OUTPUT_OK; sleep 0.05; exit 0","fixture","Fixture"));
    key_dispatch_code=0;
    assert(gui_child && panel==4 && !term_is_active());
    int before=app_focus;
    on_key(28,1);on_key(106,1);
    assert(app_focus==before && gui_trigger_key==28);
    struct appctl_reply reply={0};
    appctl_open(0,(const unsigned char *)"files",5,&reply);
    assert(reply.result==APPCTL_BUSY && !apps_start("files"));
    assert(!gui_start("exit 0","other","Other"));
    /* Focus leave clears the launch guard, but the child still owns input. */
    struct msg m;id_keyboard=99;
    m_init(&m,id_keyboard,2);m_word(&m,1);m_word(&m,3);
    handle_event(m.b,m.o,id_keyboard,2);assert(!gui_trigger_key);
    on_key(106,1);assert(app_focus==before);
    finish();
    assert(panel==4 && gui_have_status && !gui_last_status);
    assert(appctl_out_total>output_before && gui_output_fd<0);
    on_key(106,1);assert(app_focus==(before+1)%APP_COUNT);
    /* Fast startup failure must not let the queued Enter select a new app. */
    panel=4;app_focus=0;key_dispatch_code=28;
    assert(gui_start("exit 7","failure","Failure"));key_dispatch_code=0;
    finish();assert(gui_last_status==7 && gui_have_status && panel==4);
    on_key(28,1);assert(panel==4 && gui_trigger_key==28 && !gui_child);
    on_key(28,0);assert(!gui_trigger_key);
    /* Failure guard expires even if neither leave nor release ever arrives. */
    key_dispatch_code=28;assert(gui_start("exit 7","failure","Failure"));key_dispatch_code=0;
    finish();assert(gui_trigger_key==28 && gui_trigger_until);
    struct timespec grace={0,250000000};nanosleep(&grace,NULL);
    panel=0;focus=0;on_key(106,1);assert(!gui_trigger_key && focus==1);
    /* Back cancels a child even if it ignores TERM, without stopping UI. */
    unsigned long long ready=appctl_out_total;
    assert(gui_start("trap '' TERM; printf CANCEL_READY; exec sleep 30","stubborn","Stubborn"));
    for(int i=0;i<100 && appctl_out_total==ready;i++) {gui_drain();struct timespec t={0,1000000};nanosleep(&t,NULL);}
    assert(appctl_out_total>ready);on_key(158,1);assert(gui_cancelled && running);
    finish();assert(gui_last_status==137 && strstr(app_notice,"closed before"));
    for(int i=0;i<10;i++) {
        assert(gui_start("exit 0","repeat","Repeat"));finish();
        assert(!gui_last_status && descriptors()==baseline);
    }
    assert(gui_start("sleep 30","cancel","Cancel"));
    pid_t child=gui_child;gui_cleanup();
    assert(!gui_child && gui_output_fd<0);
    errno=0;assert(waitpid(child,NULL,WNOHANG)==-1 && errno==ECHILD);
    assert(descriptors()==baseline);
    puts("GUI_LIFECYCLE_OK return=apps output=PC failed-start=guarded focus=owned repeat=10 cleanup=reaped");
    return 0;
}

