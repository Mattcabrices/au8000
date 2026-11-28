/* Owner evidence replay and stable device selection; --probe is read-only. */
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>
#include "../platform-port/fixtures/owner-remote1127.h"
static int keys,presses,releases;
static void captured(void *ctx,const struct tvui_evdev_event *ev)
{
    (void)ctx;
    static const int codes[]={105,106,103,108,28};
    assert(ev->type==TVUI_EV_KEY && !ev->orphan);
    assert(ev->code==codes[(keys/2)%5] && ev->value==(keys%2 ? 0 : 1));
    if (ev->value) presses++; else releases++;
    keys++;
}
static void profile(struct tvui_evdev_device *d)
{
    strcpy(d->name,"Smart Control 2016");d->phys[0]=0;
    memset(d->key_bits,0,sizeof d->key_bits);
    memset(d->ev_bits,0,sizeof d->ev_bits);d->ev_bits[0]=3;
    for(int key=0;key<=90;key++)d->key_bits[key>>3]|=1u<<(key&7);
    const int arrows[]={103,105,106,108};
    for(int i=0;i<4;i++)d->key_bits[arrows[i]>>3]|=1u<<(arrows[i]&7);
}
int main(int argc,char **argv)
{
    if(argc==2 && !strcmp(argv[1],"--probe")) {
        struct tvui_evdev_set set;tvui_evdev_set_init(&set);
        int opened=tvui_evdev_discover(&set);
        int selected=tvui_evdev_select_captured_remote(&set);
        printf("CAPTURED_REMOTE_PROBE opened=%d selected=%d\n",opened,selected);
        for(size_t i=0;i<set.count;i++)
            if(set.devices[i].fd>=0 && !set.devices[i].dead)
                printf("SELECTED path=%s name=%s phys=%s\n",set.devices[i].path,
                       set.devices[i].name,set.devices[i].phys);
        tvui_evdev_close(&set);
        return selected==1 ? 0 : 1;
    }
    struct tvui_evdev_stream stream;tvui_evdev_stream_init(&stream,5);
    size_t off=0;
    while(off<sizeof owner_key_records) {
        size_t take=off%23+1;
        if(take>sizeof owner_key_records-off)take=sizeof owner_key_records-off;
        assert(!tvui_evdev_stream_feed(&stream,owner_key_records+off,take,captured,NULL));
        off+=take;
    }
    assert(keys==30 && presses==15 && releases==15 && !stream.partial_len);
    struct tvui_evdev_device d={0};profile(&d);
    assert(tvui_evdev_matches_captured_remote(&d));
    strcpy(d.path,"/dev/input/event37");
    assert(tvui_evdev_matches_captured_remote(&d));
    d.key_bits[200>>3]|=1u<<(200&7);
    assert(!tvui_evdev_matches_captured_remote(&d));
    profile(&d);strcpy(d.phys,"other/input");assert(!tvui_evdev_matches_captured_remote(&d));
    profile(&d);d.key_bits[105>>3]&=~(1u<<(105&7));d.key_bits[200>>3]|=1u<<(200&7);
    assert(!tvui_evdev_matches_captured_remote(&d));
    struct tvui_evdev_set set;int p[2],q[2];
    tvui_evdev_set_init(&set);assert(!pipe(p) && !pipe(q));
    assert(!tvui_evdev_add_fd(&set,p[0],"first") && !tvui_evdev_add_fd(&set,q[0],"second"));
    profile(&set.devices[0]);profile(&set.devices[1]);
    assert(!tvui_evdev_select_captured_remote(&set) && tvui_evdev_live_count(&set)==2);
    set.devices[1].key_bits[200>>3]|=1u<<(200&7);
    assert(tvui_evdev_select_captured_remote(&set)==1 && tvui_evdev_live_count(&set)==1);
    assert(set.devices[0].fd>=0 && set.devices[1].fd<0);
    tvui_evdev_close(&set);close(p[1]);close(q[1]);
    puts("CAPTURED_REMOTE_OK keys=30 presses=15 releases=15 selector=unique identity=renumber-safe");
    return 0;
}

