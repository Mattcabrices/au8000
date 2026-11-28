/* Integration of actual panels, remote controls and progressive Files previews. */
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>
static char preview[FW_PREVIEW_CAP+FW_PREVIEW_SLACK];
static void fixture(const char *path,int binary)
{
    FILE *f=fopen(path,"wb");assert(f);
    for(int i=0;i<8000;i++)assert(fputc(binary ? (i==0 ? 0 : i%256) : 'a'+i%26,f)!=EOF);
    assert(!fclose(f));
}
int main(void)
{
    puts("WORKSPACE_STAGE start"); fflush(stdout);
    uint32_t *fb=calloc(WIDTH*HEIGHT+2,sizeof(uint32_t)); assert(fb);
    fb[WIDTH*HEIGHT]=0x12345678;fb[WIDTH*HEIGHT+1]=0x87654321;
    puts("WORKSPACE_STAGE system"); fflush(stdout);
    panel=3;
    for(int i=0;i<200 && !sysp_have_sys;i++)sysp_tick();
    assert(sysp_have_sys && sysp_sys.uname_ok && sysp_sys.nproc);
    assert(sysp_sys.mem_total.ok && sysp_sys.mem_total.v);
    puts("WORKSPACE_STAGE system-collected"); fflush(stdout);
    int sort=sysp_sort;overview_key(28,1);assert(sysp_sort==(sort+1)%3);
    render(fb);
    /* Start a partial System pass, then switch directly to Network. */
    sp_system_step(&sysp_sampler,&sysp_sys,sp_monotonic_ms()+3000,1,0);
    assert(sysp_sampler.pass_active);
    puts("WORKSPACE_STAGE network"); fflush(stdout);
    panel=2;sysp_tick();
    assert(!sysp_sampler.pass_active && sysp_have_net && sysp_net.nif);
    render(fb);panel=0;sysp_tick();sp_sampler_close(&sysp_sampler);
    assert(!sysp_sampler.dir);
    puts("WORKSPACE_STAGE files"); fflush(stdout);
    char dir[]="/tmp/au8000-workspace-XXXXXX";assert(mkdtemp(dir));
    char path[512],old[512];snprintf(path,sizeof path,"%s/text",dir);
    snprintf(old,sizeof old,"%s/old",dir);fixture(path,0);
    struct fw_preview first,extended;int error;
    assert(fw_preview_read(path,FW_PREVIEW_FIRST,NULL,preview,sizeof preview,&first,&error)==FW_PV_OK);
    assert(first.shown==4096 && first.truncated && first.can_extend);
    assert(fw_preview_read(path,FW_PREVIEW_CAP,&first,preview,sizeof preview,&extended,&error)==FW_PV_OK);
    assert(extended.shown==8000 && !extended.truncated && !extended.can_extend);
    assert(!rename(path,old));fixture(path,0);
    assert(fw_preview_read(path,FW_PREVIEW_CAP,&first,preview,sizeof preview,&extended,&error)==FW_PV_CHANGED);
    assert(!unlink(path));fixture(path,1);
    assert(fw_preview_read(path,FW_PREVIEW_FIRST,NULL,preview,sizeof preview,&extended,&error)==FW_PV_OK);
    assert(extended.binary && strstr(preview,"00000000"));
    assert(!unlink(path));fixture(path,0);
    files_show_hidden=1;files_filter=FW_FILTER_ALL;files_sort=FW_SORT_NAME;
    assert(files_load(dir));panel=5;render(fb);
    assert(file_count==2);files_key(105);assert(files_bar==0);
    files_key(106);assert(files_bar==FILES_BAR_SORT);
    files_key(28);assert(files_sort==FW_SORT_SIZE);
    assert(!fw_visible(".hidden",'f',0,FW_FILTER_ALL));
    assert(fw_visible("folder",'d',1,FW_FILTER_FOLDERS));
    assert(!fw_visible("file",'f',1,FW_FILTER_FOLDERS));
    assert(fb[WIDTH*HEIGHT]==0x12345678 && fb[WIDTH*HEIGHT+1]==0x87654321);
    assert(!unlink(path));assert(!unlink(old));assert(!rmdir(dir));
    free(fb);
    puts("WORKSPACE_INTEGRATION_OK system=live network=live cancel=closed files=progressive binary=hex remote=toolbar render=bounds");
    return 0;
}

