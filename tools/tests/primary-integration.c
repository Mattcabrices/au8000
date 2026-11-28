/* Primary integration checks: actual registry parsing, descriptor transport and
 * remote text-preview navigation, built from the current runtime sources. */
#define _GNU_SOURCE
#include <sys/socket.h>
#include <errno.h>
#include <unistd.h>
static ssize_t short_sendmsg(int, const struct msghdr *, int);
static ssize_t short_send(int, const void *, size_t, int);
#define sendmsg short_sendmsg
#define send short_send
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef send
#undef sendmsg
#undef NDEBUG
#include <assert.h>

static int interrupt_message, interrupt_send;
static ssize_t short_sendmsg(int sock, const struct msghdr *message, int flags)
{
    if (interrupt_message) { interrupt_message = 0; errno = EINTR; return -1; }
    struct msghdr partial = *message;
    struct iovec iov = message->msg_iov[0];
    if (iov.iov_len > 3) iov.iov_len = 3;
    partial.msg_iov = &iov; partial.msg_iovlen = 1;
    return sendmsg(sock, &partial, flags);
}
static ssize_t short_send(int sock, const void *data, size_t length, int flags)
{
    if (interrupt_send) { interrupt_send = 0; errno = EINTR; return -1; }
    return send(sock, data, length > 5 ? 5 : length, flags);
}

static void check_registry(void)
{
    struct msg message;
    id_registry = 2;
    const uint32_t lengths[] = {0, 0xffffffffu, 0xfffffffdu, 1000};
    for (unsigned i=0; i<sizeof lengths/sizeof lengths[0]; i++) {
        running=1; protocol_failed=0;
        m_init(&message, id_registry, 0); m_word(&message, 1);
        m_word(&message, lengths[i]); m_word(&message, 1);
        handle_event(message.b, (uint32_t)message.o, id_registry, 0);
        assert(!running && protocol_failed);
    }
    running=1; protocol_failed=0;
    m_init(&message, id_registry, 0); m_word(&message, 13);
    m_str(&message, "wl_compositor"); m_word(&message, 3);
    handle_event(message.b, (uint32_t)message.o, id_registry, 0);
    assert(running && !protocol_failed && name_compositor==13 && ver_compositor==3);
    running=1; protocol_failed=0;
    message.b[16+strlen("wl_compositor")]='x'; /* final NUL absent */
    handle_event(message.b, (uint32_t)message.o, id_registry, 0);
    assert(!running && protocol_failed);
    puts("REGISTRY_BOUNDS_OK");
}

static void check_transport(void)
{
    int pair[2]; assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    fd=pair[0];
    int original=open("/dev/null", O_RDONLY); assert(original>=0);
    struct msg message; m_init(&message, 7, 0); m_word(&message, 8); m_word(&message, 16384);
    interrupt_message=interrupt_send=1;
    assert(!m_send(&message, original));
    unsigned char bytes[512]; size_t used=0; int received=0;
    while (used<message.o) {
        struct pollfd ready={pair[1],POLLIN,0}; assert(poll(&ready,1,1000)==1);
        struct iovec iov={bytes+used,sizeof bytes-used};
        union { struct cmsghdr align; char data[CMSG_SPACE(8*sizeof(int))]; } ancillary;
        struct msghdr incoming={0}; incoming.msg_iov=&iov; incoming.msg_iovlen=1;
        incoming.msg_control=ancillary.data; incoming.msg_controllen=sizeof ancillary.data;
        ssize_t count=recvmsg(pair[1],&incoming,0); assert(count>0); used+=(size_t)count;
        assert(!(incoming.msg_flags & MSG_CTRUNC));
        for (struct cmsghdr *c=CMSG_FIRSTHDR(&incoming); c; c=CMSG_NXTHDR(&incoming,c)) {
            if (c->cmsg_level!=SOL_SOCKET || c->cmsg_type!=SCM_RIGHTS) continue;
            size_t total=(c->cmsg_len-CMSG_LEN(0))/sizeof(int);
            for (size_t i=0;i<total;i++) {
                int got; memcpy(&got,CMSG_DATA(c)+i*sizeof(int),sizeof got);
                assert(got>=0); close(got); received++;
            }
        }
    }
    assert(used==message.o && !memcmp(bytes,message.b,used) && received==1);
    assert(!interrupt_message && !interrupt_send);
    close(original); close(pair[0]); close(pair[1]);
    puts("SHORT_WRITE_FD_ONCE_OK");
}

static void check_preview_scroll(void)
{
    panel=5; file_preview=1; file_preview_offset=0;
    size_t used=0;
    for (int row=0;row<60;row++) used+=(size_t)snprintf(file_text+used,sizeof file_text-used,"row %02d\n",row);
    assert(file_preview_lines()==60);
    apps_key(106,1); assert(file_preview_offset==23);
    apps_key(108,1); assert(file_preview_offset==24);
    apps_key(106,0); assert(file_preview_offset==24); /* key release */
    for (int i=0;i<100;i++) apps_key(106,1);
    assert(file_preview_offset==37);
    apps_key(103,1); assert(file_preview_offset==36);
    apps_key(105,1); assert(file_preview_offset==13);
    apps_key(105,1); assert(file_preview_offset==0);
    char line[105]; const char *text=file_text;
    for (int i=0;i<37;i++) text=apps_text_line(text,line);
    apps_text_line(text,line); assert(!strcmp(line,"row 37"));
    memset(file_text,'x',208); file_text[208]=0;
    assert(file_preview_lines()==2); /* exact-width lines don't add a phantom row */
    strcpy(file_text,"a\n\nb\n"); assert(file_preview_lines()==3);
    file_preview_offset=0; apps_key(106,1); assert(!file_preview_offset);
    int previous_focus=file_focus;
    apps_key(158,1); assert(panel==5 && !file_preview && file_focus==previous_focus);
    puts("REMOTE_PREVIEW_SCROLL_OK");
}
int main(void)
{
    check_registry();
    check_transport();
    check_preview_scroll();
    puts("PRIMARY_INTEGRATION_OK");
    return 0;
}
