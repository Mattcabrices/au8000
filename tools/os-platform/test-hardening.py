#!/usr/bin/env python3
"""Local Linux lifecycle regression tests; never contact the TV."""
import os
import pathlib
import signal
import subprocess
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[2]
BUILD = pathlib.Path(os.environ.get('AU_PLATFORM_HOST_BUILD', ROOT / 'local/os-platform-hardening/build/host'))
INIT = BUILD / 'au-init'


def run(config, sidecar=True):
    return subprocess.run([str(INIT)] + (['--sidecar'] if sidecar else []) +
                          ['--config', str(config)], capture_output=True, text=True, timeout=20)


def main():
    with tempfile.TemporaryDirectory(prefix='au-hardening-') as temp:
        tmp = pathlib.Path(temp)
        cfg = tmp / 'config'
        cfg.write_text('shutdown exit\n')
        assert run(cfg, False).returncode == 2
        for directive in ('hostname forbidden', 'shutdown poweroff', 'shutdown reboot'):
            cfg.write_text(directive + '\n')
            assert run(cfg).returncode == 1, directive
        print('PASS explicit-sidecar-and-global-operation-rejection')
        cfg.write_text('app ' + 'x' * 600 + '\n')
        assert run(cfg).returncode == 1
        cfg.write_text('log /dev/stderr\nshutdown exit\n')
        inherited_log = tmp / 'inherited.log'
        with inherited_log.open('w') as inherited:
            inherited.write('PRESERVE_INHERITED_PREFIX\n')
            inherited.flush()
            subprocess.run([str(INIT), '--sidecar', '--config', str(cfg)],
                           stderr=inherited, check=True)
        assert inherited_log.read_text().startswith('PRESERVE_INHERITED_PREFIX')
        print('PASS overlong-config-rejection-and-inherited-log-preservation')

        # A parent exits leaving a TERM-ignoring child in its original group.
        # Subreaper adoption + group kill must reap it before supervisor exit.
        helper = tmp / 'forker.c'
        helper.write_text('''#include <unistd.h>
#include <signal.h>
#include <stdio.h>
int main(int argc, char **argv) {
  pid_t p = fork();
  if (p < 0) return 2;
  if (!p) { signal(SIGTERM, SIG_IGN); for (;;) pause(); }
  FILE *f = fopen(argv[1], "w"); if (!f) return 3;
  fprintf(f, "%ld\\n", (long)p); fclose(f);
  usleep(200000); if (argc > 2) for (;;) pause(); return 0;
}''')
        child = tmp / 'forker'
        subprocess.run(['cc', '-D_DEFAULT_SOURCE', '-Wall', '-Wextra', '-Werror', str(helper), '-o', str(child)], check=True)
        pidfile = tmp / 'pid'
        cfg.write_text(f'log /dev/stderr\nshutdown exit\napp fork {child} {pidfile}\n')
        result = run(cfg)
        assert result.returncode == 0, result.stdout + result.stderr
        pid = int(pidfile.read_text())
        assert not pathlib.Path(f'/proc/{pid}').exists(), f'child survives: {pid}'
        print('PASS orphan-adoption-stubborn-descendant-kill-and-reap')
        cfg.write_text(f'log /dev/stderr\nshutdown exit\napp fork {child} {pidfile} hold\n')
        pidfile.unlink()
        proc = subprocess.Popen([str(INIT), '--sidecar', '--config', str(cfg)],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        deadline = time.monotonic() + 5
        while not pidfile.exists() and time.monotonic() < deadline:
            time.sleep(.01)
        assert pidfile.exists()
        time.sleep(.3)
        proc.send_signal(signal.SIGTERM)
        output = proc.communicate(timeout=15)
        assert proc.returncode == 0, output
        assert not pathlib.Path(f'/proc/{int(pidfile.read_text())}').exists()
        print('PASS signal-shutdown-kills-stubborn-descendant')

        # An orphan can exit before its still-running parent; waitpid(-1)
        # must reap that adopted child independently of configured leaders.
        helper.write_text('''#include <unistd.h>
#include <stdio.h>
int main(void) {
 if (!fork()) { if (!fork()) { usleep(200000); _exit(0); } _exit(0); }
 sleep(1); return 0;
}''')
        subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', str(helper), '-o', str(child)], check=True)
        cfg.write_text(f'log /dev/stderr\nshutdown exit\napp fork {child}\n')
        result = run(cfg)
        assert result.returncode == 0 and 'orphan_reaped' in result.stderr, result.stderr
        print('PASS asynchronous-orphan-reaping')

        # Exercise actual log truncation repeatedly through capability output.
        # The test translation unit exposes log_line without modifying runtime.
        harness = tmp / 'log-test.c'
        harness.write_text(f'''#define main runtime_main
#include "{ROOT / 'tools/os-platform/au-init.c'}"
#undef main
int main(int argc, char **argv) {{
 (void)argc; log_fd = open(argv[1], O_WRONLY|O_CREAT|O_TRUNC, 0600);
 log_regular = 1;
 for (int i=0;i<10000;i++) log_line("retention-test %d", i);
 close(log_fd); return 0;
}}
''')
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', str(harness), '-o', str(tmp/'log-test')], check=True)
        logfile = tmp / 'log'
        subprocess.run([str(tmp/'log-test'), str(logfile)], check=True)
        assert 0 < logfile.stat().st_size <= 65536
        assert '9999' in logfile.read_text()
        print('PASS bounded-log-retention')

        # Compile-time syscall doubles: cannot mount, rename host or power off.
        # A watchdog proves PID1 remains alive after fatal/config/reboot errors.
        shim = tmp / 'pid1-shim.c'
        shim.write_text('''#include <sys/types.h>
#include <unistd.h>
#include <errno.h>
pid_t test_getpid(void) { return 1; }
int test_mount(const char*a,const char*b,const char*c,unsigned long d,const void*e)
 { (void)a;(void)b;(void)c;(void)d;(void)e; errno=EPERM; return -1; }
int test_reboot(int a) { (void)a; errno=EPERM; return -1; }
int test_hostname(const char*a,size_t b) { (void)a;(void)b;errno=EPERM;return -1; }
void test_sync(void) {}
__attribute__((constructor)) static void watchdog(void) { alarm(2); }
''')
        fake = tmp / 'pid1-test'
        subprocess.run(['cc', '-Dgetpid=test_getpid', '-Dmount=test_mount',
                        '-Dreboot=test_reboot', '-Dsethostname=test_hostname', '-Dsync=test_sync',
                        str(ROOT/'tools/os-platform/au-init.c'), str(shim), '-o', str(fake)], check=True)
        for text in (None, 'log /dev/stderr\nshutdown exit\n',
                     'log /dev/stderr\nshutdown poweroff\n', 'log /dev/stderr\nshutdown reboot\n'):
            if text is not None:
                cfg.write_text(text)
            path = cfg if text is not None else tmp/'missing'
            result = subprocess.run([str(fake), '--config', str(path)], capture_output=True, timeout=5)
            assert result.returncode == -signal.SIGALRM, result
            if text and ('poweroff' in text or 'reboot' in text):
                assert b'reboot_failed' in result.stderr
        print('PASS PID1-config-exit-and-reboot-failure-stay-alive')
    print('AU_INIT_HARDENING_OK')


if __name__ == '__main__':
    main()
