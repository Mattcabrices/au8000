/* Actual UI event routing: passive evdev disconnect and overflow recovery. */
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>
static void event_to_pipe(int out,uint16_t type,uint16_t code,int32_t value)
{
    struct tvui_evdev_wire_event ev={0,0,type,code,value};
    assert(write(out,&ev,sizeof ev)==sizeof ev);
}
static void wayland_right(void)
{
    struct msg message;id_keyboard=99;
    m_init(&message,id_keyboard,3);
    m_word(&message,1);m_word(&message,0);m_word(&message,106);m_word(&message,1);
    handle_event(message.b,message.o,id_keyboard,3);
}
int main(void)
{
    int p[2];assert(!pipe(p));
    tvui_evdev_set_init(&input_set);assert(!tvui_evdev_add_fd(&input_set,p[0],"fixture"));
    assert(tvui_evdev_live_count(&input_set)==1);
    direct_input=direct_active=1;focus=panel=0;running=1;
    wayland_right();assert(focus==0);
    event_to_pipe(p[1],TVUI_EV_KEY,106,1);direct_input_tick();assert(focus==1);
    event_to_pipe(p[1],TVUI_EV_KEY,106,0);
    event_to_pipe(p[1],TVUI_EV_KEY,42,1);direct_input_tick();assert(shift_down);
    term_shift=term_ctrl=term_alt=1;
    event_to_pipe(p[1],TVUI_EV_SYN,3,0); /* SYN_DROPPED */
    event_to_pipe(p[1],TVUI_EV_KEY,106,1);
    direct_input_tick();
    assert(!shift_down && !term_shift && !term_ctrl && !term_alt && focus==1);
    event_to_pipe(p[1],TVUI_EV_SYN,0,0); /* SYN_REPORT */
    event_to_pipe(p[1],TVUI_EV_KEY,106,2); /* orphan repeat stays ignored */
    direct_input_tick();assert(focus==1);
    event_to_pipe(p[1],TVUI_EV_KEY,106,1);direct_input_tick();assert(focus==2);
    event_to_pipe(p[1],TVUI_EV_KEY,42,1);direct_input_tick();assert(shift_down);
    close(p[1]);direct_input_tick();
    assert(!direct_active && !tvui_evdev_live_count(&input_set));
    assert(!shift_down && !term_shift && !term_ctrl && !term_alt);
    wayland_right();assert(focus==3);
    direct_input_tick();assert(!direct_active);
    tvui_evdev_close(&input_set);
    assert(!pipe(p));tvui_evdev_set_init(&input_set);
    assert(!tvui_evdev_add_fd(&input_set,p[0],"GUI handoff fixture"));
    direct_active=1;shift_down=term_shift=term_ctrl=term_alt=1;
    direct_yield_to_gui();
    assert(!direct_active && direct_gui_handoff && !tvui_evdev_live_count(&input_set));
    assert(!shift_down && !term_shift && !term_ctrl && !term_alt);
    int before=focus;wayland_right();assert(focus==(before+1)%N_TILES);
    struct tvui_evdev_event late={0};
    late.type=TVUI_EV_KEY;late.code=106;late.value=1;
    before=focus;on_evdev(NULL,&late);assert(focus==before);
    direct_yield_to_gui(); /* idempotent */
    close(p[1]);
    puts("INPUT_FALLBACK_OK direct=single-path dropped=reset disconnect=Wayland modifiers=cleared");
    return 0;
}

