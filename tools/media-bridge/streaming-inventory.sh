#!/bin/sh
# Read-only inventory of installed Samsung/Tizen apps for the streaming-app bridge.
# Lists apps and reads package manifests only: starts, stops or changes nothing.
set -u
echo '== app_launcher -l (user 5001) =='
app_launcher -u 5001 -l 2>&1 | head -400
echo '== Streaming/media candidates (by name or id) =='
app_launcher -u 5001 -l 2>&1 |
  grep -Ei 'netflix|youtube|prime|amazon|disney|hulu|max|hbo|plex|jellyfin|emby|kodi|spotify|apple|paramount|peacock|tubi|pluto|twitch|vudu|sling|tv ?plus|media|player|video|music|gallery|dlna|smartthings' |
  head -80
echo '== Manifest headers of installed app packages =='
for base in /opt/usr/apps /usr/apps; do
  for d in "$base"/*; do
    [ -d "$d" ] || continue
    for f in "$d"/tizen-manifest.xml "$d"/config.xml "$d"/res/wgt/config.xml; do
      [ -f "$f" ] || continue
      if grep -Eqi 'netflix|youtube|prime|amazon|disney|hulu|plex|jellyfin|emby|spotify|apple|paramount|peacock|tubi|pluto|twitch|tvplus|mediaplay|videoplay|player' "$f" 2>/dev/null; then
        echo "-- $f"
        grep -Eo '(package|appid|id|name|version|type)="[^"]*"|<name[^>]*>[^<]*</name>|<label[^>]*>[^<]*</label>|<tizen:application [^>]*>' "$f" 2>/dev/null | head -12
      fi
    done
  done
done
echo '== Media-related services (state only) =='
systemctl list-units --type=service --no-legend 2>/dev/null | grep -Ei 'media|player|dlna|mmplayer|avplay' | head -30
true
