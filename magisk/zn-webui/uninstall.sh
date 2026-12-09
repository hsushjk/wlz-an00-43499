#!/system/bin/sh
# Cleanup on module removal: stop httpd, drop our temporary webroot/copies.
pkill -f "httpd -f -p 18080" 2>/dev/null
rm -f /data/local/tmp/zn-webui.log /data/local/tmp/zn-webui-err.* 2>/dev/null
# Legacy paths from the manual prototype (harmless if absent).
rm -rf /data/local/tmp/znweb 2>/dev/null
rm -f /data/local/tmp/zn-httpd.log 2>/dev/null
exit 0
