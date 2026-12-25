#!/system/bin/sh

#####################
#  HELPER FUNCTION  #
#####################
chooseport() {
  local events="${TMPDIR:-/dev/tmp}/events"
  local end_sec
  local now_sec
  local rem
  mkdir -p "${events%/*}"
  sleep 0.5
  timeout 0.2 /system/bin/getevent -l -c 1 > /dev/null 2>&1
  now_sec="$(date +%s)"
  end_sec=$((now_sec + 15))
  while true; do
    now_sec="$(date +%s)"
    rem=$((end_sec - now_sec))
    if [ "${rem}" -le 0 ]; then
      rm -f "${events}"
      ui_print "- Timeout"
      return 0
    fi
    if ! timeout "${rem}" /system/bin/getevent -l -c 1 > "${events}" 2> /dev/null; then
      rm -f "${events}"
      if [ "$(date +%s)" -ge "${end_sec}" ]; then
        ui_print "- Timeout"
      else
        ui_print "- Input unavailable"
      fi
      return 0
    fi
    if [ -s "${events}" ]; then
      if grep -qE "KEY_VOLUMEUP| 0073 " "${events}"; then
        rm -f "${events}"
        return 0
      fi
      if grep -qE "KEY_VOLUMEDOWN| 0072 " "${events}"; then
        rm -f "${events}"
        return 1
      fi
    fi
  done
}

# ======================================================================================= #

check_cpu_arch() {
  local abi
  abi="$(getprop ro.product.cpu.abi)"
  if [ "${abi}" != "arm64-v8a" ] && [ "${abi}" != "armeabi-v7a" ]; then
    abort "err: cpu arch unsupported -> ${abi}"
  fi
}

check_api_compat() {
  local api_level
  api_level="$(getprop ro.build.version.sdk)"

  case "${api_level}" in
    "" | *[!0-9]*)
      abort "err: sdk prop unreadable"
      ;;
  esac

  if [ "${api_level}" -lt 30 ]; then
    abort "err: api level low -> required >= 30 got ${api_level}"
  fi
}

check_kernel_compat() {
  local kernel_ver major minor rest
  kernel_ver="$(uname -r)"
  kernel_ver="${kernel_ver%%-*}"
  major="${kernel_ver%%.*}"
  rest="${kernel_ver#*.}"
  minor="${rest%%.*}"
  if [ "${rest}" = "${kernel_ver}" ]; then
    minor=""
  fi

  case "${major}:${minor}" in
    *[!0-9:]* | :* | *:)
      abort "err: kernel version parse failed"
      ;;
  esac

  if [ "${major}" -lt 4 ] || { [ "${major}" -eq 4 ] && [ "${minor}" -lt 14 ]; }; then
    abort "err: kernel obsolete -> required >= 4.14 got ${kernel_ver}"
  fi
}

check_psi_nodes() {
  if [ ! -r "/proc/pressure/cpu" ] || [ ! -w "/proc/pressure/cpu" ]; then
    abort "err: psi node inaccessible -> /proc/pressure/cpu"
  fi
}

print_header() {
  local mod_id mod_name mod_version mod_versioncode mod_author mod_description
  mod_id="$(sed -n "s/^id=//p" "${MODPATH}/module.prop")"
  mod_name="$(sed -n "s/^name=//p" "${MODPATH}/module.prop")"
  mod_version="$(sed -n "s/^version=//p" "${MODPATH}/module.prop")"
  mod_versioncode="$(sed -n "s/^versionCode=//p" "${MODPATH}/module.prop")"
  mod_author="$(sed -n "s/^author=//p" "${MODPATH}/module.prop")"
  mod_description="$(sed -n "s/^description=//p" "${MODPATH}/module.prop")"

  ui_print "*******************************************"
  ui_print "  ID           : ${mod_id}"
  ui_print "  Name         : ${mod_name}"
  ui_print "  Version      : ${mod_version}"
  ui_print "  Version Code : ${mod_versioncode}"
  ui_print "  Author       : ${mod_author}"
  ui_print "  Description  : ${mod_description}"
  ui_print "*******************************************"
}

extract_binary() {
  local abi
  abi="$(getprop ro.product.cpu.abi)"
  mkdir -p "${MODPATH}/system/bin"

  unzip -j -o "${ZIPFILE}" "system/bin/${abi}/pgovd" -d "${MODPATH}/system/bin" >&2 \
    || abort "err: binary extract failed -> ${abi}"
}

extract_conf() {
  local existing_conf="/data/adb/modules/pgovd/system/etc/pgovd.conf"
  local target_conf="${MODPATH}/system/etc/pgovd.conf"

  if [ -f "${existing_conf}" ] || [ -f "${target_conf}" ]; then
    ui_print "- Existing conf found:"
    ui_print "  [Vol+] Keep"
    ui_print "  [Vol-] Reset"

    if chooseport; then
      ui_print "- Kept existing conf"
      if [ -f "${existing_conf}" ] && [ "${existing_conf}" != "${target_conf}" ]; then
        mkdir -p "${MODPATH}/system/etc"
        cp -f "${existing_conf}" "${target_conf}" \
          || abort "err: conf copy failed"
      fi
      return 0
    fi

    ui_print "- Overwriting with default"
  fi

  unzip -o "${ZIPFILE}" 'system/etc/pgovd.conf' -d "${MODPATH}" >&2 \
    || abort "err: conf extract failed"
}

extract_services() {
  unzip -o "${ZIPFILE}" 'service.sh' 'uninstall.sh' -d "${MODPATH}" >&2 \
    || abort "err: service extract failed"
}

set_permissions() {
  set_perm_recursive "${MODPATH}" 0 0 0755 0644
  set_perm "${MODPATH}/system/bin/pgovd" 0 0 0755 u:object_r:system_file:s0
  set_perm "${MODPATH}/system/etc/pgovd.conf" 0 0 0644
  set_perm "${MODPATH}/service.sh" 0 0 0755
  set_perm "${MODPATH}/uninstall.sh" 0 0 0755
}

cleanup() {
  rm -f "${TMPDIR:-/dev/tmp}/events"
  rm -rf "${MODPATH}/common"
}
