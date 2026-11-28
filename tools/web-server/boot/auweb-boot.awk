#!/usr/bin/gawk -f
# AU8000 web server autostart (mattcabrices.com).
# Installed at /opt/etc/au8000/auweb-boot.awk and called by one guarded line
# at the end of the SamPwn boot hook (/opt/etc/parseinfo.sh), after SamPwn's
# own units are started. It runs as its own gawk process, so an error here
# cannot affect SamPwn. It writes a transient unit under /run (tmpfs) and
# starts it without blocking.
# Kill switch: touch /opt/etc/au8000/auweb.disabled
BEGIN {
    if (system("/bin/test -e /opt/etc/au8000/auweb.disabled") == 0) exit
    w = "/opt/usr/local/au8000/web"
    rt = "/opt/usr/local/au8000/releases/0.18-0636fe025da3/runtime/elf-run.dll"
    unit = "/run/systemd/system/au8000-web.service"
    print "[Unit]"                                                > unit
    print "Description=AU8000 web server (mattcabrices.com)"      > unit
    print "ConditionPathExists=" w "/bin/auweb"                   > unit
    print "ConditionPathExists=" rt                               > unit
    print "ConditionPathExists=!/opt/etc/au8000/auweb.disabled"   > unit
    print "StartLimitIntervalSec=300"                             > unit
    print "StartLimitBurst=5"                                     > unit
    print ""                                                      > unit
    print "[Service]"                                             > unit
    print "Type=simple"                                           > unit
    print "Environment=DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1"   > unit
    print "Nice=10"                                               > unit
    print "ExecStartPre=/bin/sleep 20"                            > unit
    print "ExecStart=/usr/bin/dotnet " rt " " w "/bin/auweb --root " w "/site --port 8088" > unit
    print "Restart=on-failure"                                    > unit
    print "RestartSec=15"                                         > unit
    print "TimeoutStartSec=90"                                    > unit
    print "TimeoutStopSec=5"                                      > unit
    print "StandardOutput=append:" w "/auweb.log"                 > unit
    print "StandardError=append:" w "/auweb.log"                  > unit
    close(unit)
    system("/bin/chmod 644 " unit " 2>/dev/null")
    system("/bin/systemctl start --no-block au8000-web.service >/dev/null 2>&1")
    exit
}
