[ "$ARCH" = arm64 ] || abort "! Only arm64 is supported"

old="/data/adb/modules/$MODID/config.conf"
if [ -f "$old" ]; then
  new="$(cat "$MODPATH/config.conf")"
  old_ver="$(sed -n 's/^versionCode=//p' "/data/adb/modules/$MODID/module.prop" 2>/dev/null)"
  if [ "${old_ver:-0}" -lt 141 ]; then
    sed 's/^\(cpu_lock=.*\) luna\.safe\.luna:luna$/\1/; s/^\(cpu_lock=.*\) luna\.safe\.luna:luna /\1 /' "$old" > "$MODPATH/config.conf"
  else
    cat "$old" > "$MODPATH/config.conf"
  fi
  echo "$new" | while read -r line; do
    grep -q "^${line%%=*}=" "$old" || echo "$line" >> "$MODPATH/config.conf"
  done
  ui_print "- Kept your settings"
fi
