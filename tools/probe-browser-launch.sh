#!/bin/sh
set -u
echo '== Browser state before launch =='
app_launcher -u 5001 -r org.tizen.browser 2>&1
echo '== Open installed browser =='
app_launcher -u 5001 -s org.tizen.browser 2>&1
launch_rc=$?
echo "launch_exit=$launch_rc"
sleep 3
echo '== Browser state after launch =='
app_launcher -u 5001 -r org.tizen.browser 2>&1
echo '== Relevant processes =='
ps -eo pid,comm | grep -Ei 'browser|chromium|webprocess' | head -20
echo '== Board identifiers =='
for f in /proc/device-tree/model /proc/device-tree/compatible; do
  echo "$f"
  cat "$f"
  echo
done
exit "$launch_rc"
