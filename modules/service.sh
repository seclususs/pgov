#!/system/bin/sh
MODDIR=${0%/*}

"${MODDIR}/system/bin/pgovd" > /dev/null 2>&1 &
