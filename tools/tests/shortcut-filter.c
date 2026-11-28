/* Exercise the production key routing and authoritative grab replies. */
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>
static void reply(uint32_t surface,uint32_t key,uint32_t mode,uint32_t error,unsigned bytes)
{
    struct msg m; m_init(&m,id_keyrouter,0);m_word(&m,surface);m_word(&m,key);m_word(&m,mode);m_word(&m,error);
    handle_event(m.b,bytes,id_keyrouter,0);
}
int main(void)
{
    running=1;id_keyrouter=100;id_surface=101;
    reply(101,234,4,0,24);assert(shortcut_grab_mask==1 && shortcut_reply_mask==1);
    reply(101,229,4,5,24);assert(shortcut_grab_mask==1 && shortcut_reply_mask==3);
    reply(101,568,2,0,24);assert(shortcut_grab_mask==1 && shortcut_reply_mask==7);
    reply(102,229,4,0,24);assert(shortcut_grab_mask==1);
    reply(101,999,4,0,24);assert(shortcut_grab_mask==1);
    reply(101,229,4,0,24);reply(101,568,4,0,24);assert(shortcut_grab_mask==7);
    reply(101,234,4,4,24);assert(shortcut_grab_mask==6);
    block_app_shortcuts=1;panel=focus=0;
    for(unsigned i=0;i<3;i++) {on_key(shortcut_xkb[i]-8,1);on_key(shortcut_xkb[i]-8,0);}
    assert(shortcut_events==3 && focus==0 && panel==0 && running);
    on_key(106,1);assert(focus==1); /* normal navigation remains live */
    on_key(116,1);assert(!running); /* existing power exit remains live */
    running=1;protocol_failed=0;reply(101,234,4,0,20);
    assert(protocol_failed && !running && shortcut_grab_mask==6);
    running=1;mic_input_enabled=1;
    reply(101,224,4,0,24);assert((shortcut_grab_mask&8)==8);
    on_key(216,1);assert(mic_pressed && running);
    on_key(216,0);assert(!mic_pressed && running);
    puts("SHORTCUT_FILTER_OK");return 0;
}
