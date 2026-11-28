#!/bin/sh
# Read-only: map streaming app IDs to their installed package directories.
# No backslash line continuations: tools/tv-exec.py passes the script through sh -c.
set -u
APPS="org.tizen.netflix-app com.samsung.tv.cobalt-yt 9Ur5IzDKqV.TizenYouTube org.tizen.primevideo MCmYXNxgcu.DisneyPlus LBUAQX1exg.Hulu cj37Ni3qXM.HBONow com.samsung.tv.aria-video gzcc4LRFBF.Peacock rJyOSqC6Up.CBSAllAccess kIciSQlYEM.plex 3KA0pm7a7V.TubiTV rJeHak5zRg.Spotify com.samsung.tv.tvPlusDeeplinker org.tizen.mycontent-video-player-tv"
for app in $APPS; do
  found=""
  for base in /opt/usr/apps /usr/apps /opt/usr/globalapps /usr/globalapps; do
    [ -d "$base" ] || continue
    for f in "$base"/*/tizen-manifest.xml "$base"/*/res/wgt/config.xml "$base"/*/config.xml; do
      [ -f "$f" ] || continue
      if grep -q "\"$app\"" "$f" 2>/dev/null; then found="$found ${f%%/tizen-manifest.xml}"; fi
    done
  done
  echo "$app ->${found:- (not found)}"
done
echo "== state (is-running only) =="
for app in org.tizen.netflix-app com.samsung.tv.cobalt-yt kIciSQlYEM.plex; do
  printf '%s: ' "$app"; app_launcher -u 5001 -r "$app" 2>&1 | tail -1
done
true
