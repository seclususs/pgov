#!/system/bin/sh

#####################
#  HELPER FUNCTION  #
#####################
chooseport() {
  local events="${TMPDIR:-/dev/tmp}/events"
  local end_sec
  local now_sec
  local rem
  sleep 0.5
  timeout 0.2 /system/bin/getevent -l -c 1 > /dev/null 2>&1
  now_sec="$(date +%s)"
  end_sec=$((now_sec + 15))
  while true; do
    now_sec="$(date +%s)"
    rem=$((end_sec - now_sec))
    if [ "${rem}" -le 0 ]; then
      rm -f "${events}"
      ui_print "- Timeout: keeping existing conf"
      return 0
    fi
    timeout "${rem}" /system/bin/getevent -l -c 1 > "${events}" 2> /dev/null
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

  if [ -z "${api_level}" ]; then
    abort "err: sdk prop unreadable"
  fi

  if [ "${api_level}" -lt 30 ]; then
    abort "err: api level low -> required >= 30 got ${api_level}"
  fi
}

check_kernel_compat() {
  local kernel_ver major minor
  kernel_ver="$(uname -r | cut -d'-' -f1)"
  major="$(echo "${kernel_ver}" | cut -d'.' -f1)"
  minor="$(echo "${kernel_ver}" | cut -d'.' -f2)"

  if [ -z "${major}" ] || [ -z "${minor}" ]; then
    abort "err: kernel version parse failed"
  fi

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
  mkdir -p "${MODPATH}/system/bin"

  if [ "${IS64BIT}" = true ]; then
    unzip -j -o "${ZIPFILE}" 'system/bin/arm64-v8a/pgovd' -d "${MODPATH}/system/bin" >&2 ||
      abort "err: failed to extract arm64 binary"
  else
    unzip -j -o "${ZIPFILE}" 'system/bin/armeabi-v7a/pgovd' -d "${MODPATH}/system/bin" >&2 ||
      abort "err: failed to extract arm32 binary"
  fi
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
        cp -f "${existing_conf}" "${target_conf}"
      fi
      return 0
    fi

    ui_print "- Overwriting with default"
  fi

  unzip -o "${ZIPFILE}" 'system/etc/pgovd.conf' -d "${MODPATH}" >&2
}

extract_services() {
  unzip -o "${ZIPFILE}" 'service.sh' 'uninstall.sh' -d "${MODPATH}" >&2
}

set_permissions() {
  set_perm_recursive "${MODPATH}" 0 0 0755 0644
  set_perm "${MODPATH}/system/bin/pgovd" 0 0 0755 u:object_r:system_file:s0
  set_perm "${MODPATH}/system/etc/pgovd.conf" 0 0 0644
  set_perm "${MODPATH}/service.sh" 0 0 0755 u:object_r:script_exec:s0
  set_perm "${MODPATH}/uninstall.sh" 0 0 0755
}

cleanup() {
  rm -f "${TMPDIR:-/dev/tmp}/events"
  rm -rf "${MODPATH}/common"
}
