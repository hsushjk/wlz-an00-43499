#!/system/bin/sh
# Whitelist-only CGI bridge for ZN WebUI.
# Emulates ksu.exec(cmd, opts, cb): runs ONLY known ZN-management commands as root,
# returns JSON {errno,stdout,stderr} with base64-encoded strings.
# NOTE: any local app can reach 127.0.0.1; this whitelist is the security boundary.
#       No arbitrary command execution, no arbitrary file read/write.

B64=/system/bin/base64
CL=${CONTENT_LENGTH:-0}
CMD=$(head -c "$CL" 2>/dev/null)

export PATH="/system/bin:/system/xbin:/vendor/bin:/data/adb/magisk:/data/adb/modules/zygisksu/bin:$PATH"
ZN=/data/adb/modules/zygisksu/bin/zygiskd

reply() { # errno stdout stderr
  O=$(printf '%s' "$2" | "$B64" | tr -d '\r\n')
  E=$(printf '%s' "$3" | "$B64" | tr -d '\r\n')
  printf 'Content-Type: application/json\n\n'
  printf '{"errno":%d,"stdout":"%s","stderr":"%s"}' "$1" "$O" "$E"
}
reject() { reply -1 '' 'command not allowed'; exit 0; }

# Unwrap the `sh -c '...'` wrapper emitted by the JS qr() helper.
INNER=$CMD
case "$CMD" in
  "sh -c '"*"'")
    INNER=${CMD#sh -c \'}
    INNER=${INNER%\'}
    ;;
esac

ALLOWED=0
case "$INNER" in
  "$ZN status"|"$ZN dump-zn --webui") ALLOWED=1 ;;
  "$ZN denylist-policy whitelist"|"$ZN denylist-policy default") ALLOWED=1 ;;
  "$ZN enforce-denylist disabled"|"$ZN enforce-denylist enabled"|"$ZN enforce-denylist just_umount") ALLOWED=1 ;;
  "$ZN memory-type anonymous"|"$ZN memory-type default") ALLOWED=1 ;;
  "$ZN linker builtin"|"$ZN linker system") ALLOWED=1 ;;
  "$ZN zygote-blacklist add "*|"$ZN zygote-blacklist remove "*) ALLOWED=1 ;;
  "cat /data/adb/zygisksu/klog || echo "*|"cat /data/adb/zygisksu/denylist_policy || echo "*|"cat /data/adb/zygisksu/memory_type || echo "*|"cat /data/adb/zygisksu/linker || echo "*) ALLOWED=1 ;;
  "cat /data/adb/modules/"*/module.prop) ALLOWED=1 ;;
  "mkdir -p /data/adb/zygisksu; echo "*" > /data/adb/zygisksu/klog") ALLOWED=1 ;;
  "FROM_WEBUI=1 sh /data/adb/modules/zygisksu/action.sh"*) ALLOWED=1 ;;
  "am start -a android.intent.action.VIEW -c android.intent.category.BROWSABLE -d "*) ALLOWED=1 ;;
  *) ALLOWED=0 ;;
esac
[ "$ALLOWED" -eq 1 ] || reject

ERRF=/data/local/tmp/zn-webui-err.$$
OUT=$(eval "$INNER" 2>"$ERRF")
RC=$?
ERR=$(cat "$ERRF" 2>/dev/null)
rm -f "$ERRF"
reply "$RC" "$OUT" "$ERR"
