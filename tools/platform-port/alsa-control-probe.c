/*
 * Read-only ALSA control-device probe.
 * Opens controlC0..C2 O_RDWR (no control writes), reads PVERSION and CARD_INFO.
 * Does not open PCM devices or play sound.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sound/asound.h>

static void list_controls(int fd, int card)
{
    struct snd_ctl_elem_list list;
    memset(&list, 0, sizeof list);
    errno = 0;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) < 0) {
        printf("ELEM_LIST card=%d retry failed errno=%d (%s)\n",
               card, errno, strerror(errno));
        return;
    }
    printf("ELEM_COUNT card=%d count=%u\n", card, list.count);
    unsigned int want = list.count < 24 ? list.count : 24;
    if (want == 0)
        return;
    struct snd_ctl_elem_id *ids = calloc(want, sizeof *ids);
    if (!ids)
        return;
    memset(&list, 0, sizeof list);
    list.space = want;
    list.pids = ids;
    errno = 0;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) < 0) {
        printf("ELEM_LIST card=%d fetch failed errno=%d (%s)\n",
               card, errno, strerror(errno));
        free(ids);
        return;
    }
    for (unsigned int i = 0; i < list.used && i < want; i++)
        printf("CTL card=%d iface=%u name=\"%s\" index=%u\n",
               card, ids[i].iface, ids[i].name, ids[i].index);
    free(ids);
}

int main(void)
{
    for (int card = 0; card < 3; card++) {
        char path[64];
        snprintf(path, sizeof path, "/dev/snd/controlC%d", card);
        errno = 0;
        int fd = open(path, O_RDWR | O_CLOEXEC);
        printf("OPEN %s fd=%d errno=%d (%s)\n", path, fd, errno, strerror(errno));
        if (fd < 0)
            continue;

        int version = 0;
        errno = 0;
        int result = ioctl(fd, SNDRV_CTL_IOCTL_PVERSION, &version);
        printf("PVERSION ret=%d errno=%d (%s) version=0x%x\n",
               result, errno, strerror(errno), version);

        struct snd_ctl_card_info info;
        memset(&info, 0, sizeof info);
        errno = 0;
        result = ioctl(fd, SNDRV_CTL_IOCTL_CARD_INFO, &info);
        printf("CARD_INFO ret=%d errno=%d (%s) card=%d id=%s name=%s\n",
               result, errno, strerror(errno), info.card, info.id, info.name);
        list_controls(fd, card);
        close(fd);
    }
    return 0;
}
