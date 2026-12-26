#!/system/bin/sh
# ctl.sh status | save CONFIG | compile
cd "${0%/*}" || exit 1

soter=com.tencent.soter.soterserver

is_compiled() {
  pm art dump "$1" 2>/dev/null | grep -q '\[status=speed\]' &&
    ! ls "/data/user/0/$1/cache/oat_primary"/*/*.art >/dev/null 2>&1
}

is_installed() {
  [ -n "$(pm path "$1" 2>/dev/null)" ]
}

case "$1" in
status)
  sed 's/^/config./' config.conf
  for pkg in $(sed -n 's/^full_compile=[01]//p' config.conf); do
    if ! is_installed "$pkg"; then echo "compile.$pkg=missing"
    elif is_compiled "$pkg"; then echo "compile.$pkg=done"
    else echo "compile.$pkg=needed"
    fi
  done
  top=0
  locked=1
  for policy in /sys/devices/system/cpu/cpufreq/policy*; do
    max="$(cat "$policy/scaling_max_freq" 2>/dev/null)"
    [ -n "$max" ] || continue
    [ "$max" -gt "$top" ] && top="$max"
    [ "$(cat "$policy/scaling_min_freq" 2>/dev/null)" = "$max" ] || locked=0
  done
  if is_installed "$soter"; then echo "soter=present"; else echo "soter=missing"; fi
  echo "cpu.max=$top"
  echo "cpu.locked=$locked"
  grep '^version=' module.prop
  ;;
save)
  old="$(grep '^soter_sign=' config.conf)"
  printf '%s\n' "$2" > config.conf.tmp && chmod 644 config.conf.tmp && mv -f config.conf.tmp config.conf || exit 1
  # The service reads the switch when it starts, and the next caller starts it again.
  [ "$old" = "$(grep '^soter_sign=' config.conf)" ] || killall "$soter" 2>/dev/null
  exit 0
  ;;
compile)
  # Fully compiled apps get no app image. Packages that already are stay untouched.
  for pkg in $(sed -n 's/^full_compile=1//p' config.conf); do
    is_installed "$pkg" || continue
    if is_compiled "$pkg"; then echo "$pkg=done"; continue; fi
    am force-stop "$pkg"
    if cmd package compile -m speed -f "$pkg" >/dev/null 2>&1; then
      rm -rf "/data/user/0/$pkg/cache/oat_primary"
      echo "$pkg=compiled"
    else
      echo "$pkg=failed"
    fi
  done
  ;;
*)
  exit 1
  ;;
esac
