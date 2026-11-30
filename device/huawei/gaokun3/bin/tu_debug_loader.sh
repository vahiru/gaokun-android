#!/system/bin/sh
# 加载Turnip调试标志（用于本地快速调试）
setprop debug.tu.debug "$(cat /data/local/tmp/tu_debug 2>/dev/null)"
