find /usr /opt /mnt /media -xdev -type f "(" -iname "*.mp4" -o -iname "*.mkv" -o -iname "*.ts" -o -iname "*.mov" -o -iname "*.264" -o -iname "*.m4v" -o -iname "*.webm" ")" -size +100k 2>/dev/null | head -40
echo "MOUNTS:"; grep -E "usb|/dev/sd|/media|cifs|nfs" /proc/mounts | head
