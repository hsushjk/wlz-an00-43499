#!/system/bin/sh
# ZN WebUI for Magisk — prepare webroot + shim, then start local httpd.
MODDIR=${0%/*}
ZNDIR=/data/adb/modules/zygisksu
WEB=$MODDIR/webroot
PORT=18080

# Official ZN module must be present & enabled; otherwise nothing to serve.
if [ ! -d "$ZNDIR/webroot" ]; then
  echo "zn-webui: official Zygisk Next module not found" >/data/local/tmp/zn-webui.log
  exit 0
fi
[ -f "$ZNDIR/disable" ] && { echo "zn-webui: Zygisk Next disabled" >/data/local/tmp/zn-webui.log; exit 0; }

# Build a private webroot copy: official files stay untouched.
mkdir -p "$WEB/assets" "$WEB/cgi-bin"
cp -f "$ZNDIR/webroot/index.html" "$WEB/index.html" 2>/dev/null
cp -f "$ZNDIR/webroot/assets/"* "$WEB/assets/" 2>/dev/null

JS=$(ls "$WEB/assets"/index-*.js 2>/dev/null | head -1)
if [ -n "$JS" ] && ! grep -q 'ZN WebUI bridge shim for Magisk' "$JS"; then
  cat "$MODDIR/shim.js" "$JS" > "$JS.tmp" && mv -f "$JS.tmp" "$JS"
  chmod 644 "$JS"
fi
cp -f "$MODDIR/exec.sh" "$WEB/cgi-bin/exec.sh" 2>/dev/null
chmod 755 "$WEB/cgi-bin/exec.sh"

# Restart httpd (bound to loopback only).
pkill -f "httpd -f -p $PORT" 2>/dev/null
sleep 0.3
BB=$(command -v busybox 2>/dev/null || echo /data/adb/magisk/busybox)
nohup "$BB" httpd -f -p 127.0.0.1:$PORT -h "$WEB" \
  >/data/local/tmp/zn-webui.log 2>&1 &
sleep 0.5
echo "zn-webui: ready at http://127.0.0.1:$PORT/" >>/data/local/tmp/zn-webui.log
