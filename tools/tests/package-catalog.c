/* Exercise the real package parser, catalog, menu bounds and command builder. */
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>

static void write_file(const char *path,const char *text)
{
    int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0600); assert(fd>=0);
    size_t length=strlen(text); assert(write(fd,text,length)==(ssize_t)length);
    assert(!close(fd));
}
static void metadata(char *out,size_t cap,const char *id)
{
    snprintf(out,cap,"AUAPP1\nid=%s\nname=Test %s\ndescription=Native command\n"
        "entry=" PKG_BASE "%s-1.0-aaaaaaaaaaaa/bin/%s\nsha256="
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\n",
        id,id,id,id);
}
int main(void)
{
    char text[4098],copy[4098]; struct installed_package value;
    metadata(text,sizeof text,"au-system");
    strcpy(copy,text); assert(pkg_parse(copy,strlen(copy),&value));
    assert(!strcmp(value.id,"au-system"));
    strcpy(copy,text); copy[strlen(copy)-1]=0; assert(!pkg_parse(copy,strlen(copy),&value));
    snprintf(copy,sizeof copy,"%sid=other\n",text); assert(!pkg_parse(copy,strlen(copy),&value));
    assert(pkg_arguments_ok("--json summary") && !pkg_arguments_ok("summary; echo bad"));
    snprintf(copy,sizeof copy,"%sarguments=summary\n",text);
    assert(pkg_parse(copy,strlen(copy),&value) && !strcmp(value.arguments,"summary"));
    snprintf(copy,sizeof copy,"%sarguments=summary;echo\n",text);
    assert(!pkg_parse(copy,strlen(copy),&value));
    snprintf(copy,sizeof copy,"%skind=gui\n",text);
    assert(pkg_parse(copy,strlen(copy),&value) && value.gui);
    snprintf(copy,sizeof copy,"%skind=cli\n",text);
    assert(pkg_parse(copy,strlen(copy),&value) && !value.gui);
    snprintf(copy,sizeof copy,"%skind=unknown\n",text);
    assert(!pkg_parse(copy,strlen(copy),&value));
    assert(!pkg_id_ok("../bad") && !pkg_id_ok("-bad") && !pkg_id_ok("bad-"));
    assert(!pkg_path_ok("/tmp/../bin/sh") && !pkg_path_ok("/tmp/a;echo") && !pkg_path_ok("/tmp//a"));
    assert(!pkg_path_ok("/") && !pkg_hex_ok("aabb"));
    memset(copy,'x',4097); assert(!pkg_parse(copy,4097,&value));
    assert(!pkg_parse(copy,0,&value));
    char dir[]="/tmp/au8000-catalog-XXXXXX"; assert(mkdtemp(dir));
    char path[512],target[512],data[4098];
    for(int i=0;i<20;i++) {
        char id[20]; snprintf(id,sizeof id,"app-%02d",i);
        metadata(data,sizeof data,id);
        snprintf(path,sizeof path,"%s/%s.app",dir,id); write_file(path,data);
    }
    snprintf(path,sizeof path,"%s/invalid.app",dir); write_file(path,"AUAPP1\nid=bad\n");
    snprintf(target,sizeof target,"%s/app-00.app",dir);
    snprintf(path,sizeof path,"%s/link.app",dir); assert(!symlink(target,path));
    snprintf(path,sizeof path,"%s/fifo.app",dir); assert(!mkfifo(path,0600));
    apps_load_packages(dir);
    assert(installed_package_count==PKG_LIMIT);
    assert(installed_package_omitted>=4);
    assert(APP_COUNT==BUILTIN_APP_COUNT+PKG_LIMIT);
    for(int i=1;i<installed_package_count;i++)
        assert(strcmp(installed_packages[i-1].id,installed_packages[i].id)<0);
    uint32_t *pixels=calloc(1,SHM_SIZE); assert(pixels);
    panel=4; app_focus=APP_COUNT-1; apps_render(pixels);
    assert(pixels[WIDTH*HEIGHT-1]==C_BG);
    free(pixels);
    for (int i=1;i<20;i++) {
        snprintf(path,sizeof path,"%s/app-%02d.app",dir,i); assert(!unlink(path));
    }
    apps_load_packages(dir);
    assert(installed_package_count==1 && installed_package_rejected==3);
    assert(appctl_valid_id((const unsigned char *)"au-system",9));
    assert(appctl_valid_id((const unsigned char *)"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",40));
    assert(!appctl_valid_id((const unsigned char *)"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",41));
    unsetenv("AU8000_LOADER");
    assert(!apps_start(app_catalog[BUILTIN_APP_COUNT].id));
    assert(panel==4 && strstr(app_notice,"runtime is unavailable"));
    char loader[512],entry[512],command[2048];
    snprintf(loader,sizeof loader,"%s/loader",dir); write_file(loader,"fixture\n");
    snprintf(entry,sizeof entry,"%s/entry",dir); write_file(entry,"fixture\n");
    strcpy(value.entry,entry); memset(value.sha256,'b',64); value.sha256[64]=0;
    assert(pkg_command(&value,loader,command,sizeof command));
    assert(strstr(command,"sha256sum -c - && echo") && strstr(command,PKG_LOADER_SHA));
    assert(!pkg_command(&value,loader,command,20));
    assert(!pkg_command(&value,"/tmp/missing/runtime",command,sizeof command));
    DIR *cleanup=opendir(dir); assert(cleanup); struct dirent *ent;
    while((ent=readdir(cleanup))) {
        if(!strcmp(ent->d_name,".")||!strcmp(ent->d_name,"..")) continue;
        assert(!unlinkat(dirfd(cleanup),ent->d_name,0));
    }
    closedir(cleanup); assert(!rmdir(dir));
    puts("PACKAGE_CATALOG_OK parse=bounds registry=bounded menu=paged command=pinned");
    return 0;
}
