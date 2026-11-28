/* Opt-in headless application session; include after app-control/appctl-tvui.h.
 * Uses the same terminal/apps and private local control socket as the visible UI.
 * It never connects to Wayland or allocates a display buffer.
 */
#ifndef TVUI_HEADLESS_H
#define TVUI_HEADLESS_H

static int headless_session(const char *control_path, const char *start_app,
                            int max_seconds)
{
    if (!control_path || !*control_path) {
        fprintf(stderr, "--headless requires --control PATH\n");
        return 2;
    }
    char err[256];
    if (appctl_start(control_path, err, sizeof err)) {
        fprintf(stderr, "control: %s\n", err);
        return 2;
    }
    signal(SIGTERM, request_stop);
    signal(SIGINT, request_stop);
    signal(SIGHUP, request_stop);
    int result = 0;
    if (start_app && !apps_start(start_app)) {
        fprintf(stderr, "Unknown app: %s\n", start_app);
        result = 2;
    } else {
        printf("CONTROL_SOCKET %s\nHEADLESS_READY pid=%ld max_seconds=%d\n",
               control_path, (long)getpid(), max_seconds);
        fflush(stdout);
        struct timespec start, now;
        clock_gettime(CLOCK_MONOTONIC, &start);
        while (running && !stop_requested) {
            apps_tick();
            gui_tick();
            terminal_tick();
            appctl_tvui_ticks++;
            appctl_tick();
            sysp_tick();
            if (!running || stop_requested) break;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (max_seconds > 0 && now.tv_sec - start.tv_sec >= max_seconds) break;
            struct pollfd fds[PUMP_EXTRA_FDS + 1];
            int count = appctl_poll_fds(fds, PUMP_EXTRA_FDS);
            if (term_master >= 0) {
                fds[count].fd = term_master;
                fds[count].events = POLLIN;
                fds[count].revents = 0;
                count++;
            }
            if (poll(fds, (nfds_t)count, 100) < 0 && errno != EINTR) {
                perror("headless poll");
                result = 1;
                break;
            }
        }
    }
    int removed = appctl_stop();
    printf(removed > 0 ? "CONTROL_SOCKET_REMOVED %s\n" :
                         "CONTROL_SOCKET_LEFT %s (path no longer our socket)\n",
           control_path);
    terminal_leave();
    apps_cleanup();
    gui_cleanup();
    if (sysp_ready) sp_sampler_close(&sysp_sampler);
    printf("HEADLESS_RESULT ticks=%lu frames=%u result=%d\n",
           appctl_tvui_ticks, frames_committed, result);
    fflush(stdout);
    return result;
}
#endif
