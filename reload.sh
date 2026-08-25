#!/usr/bin/env bash
# Пересобрать, подписать ключом MOK и перезагрузить модуль. Запускать от root.
set -eu
cd "$(dirname "$0")/src"
[ "$(id -u)" = 0 ] || { echo "нужен root: sudo $0"; exit 1; }
K=$(uname -r)
make KVER="$K" >/dev/null
/usr/src/linux-headers-$K/scripts/sign-file sha256 \
    /var/lib/shim-signed/mok/MOK.priv /var/lib/shim-signed/mok/MOK.der \
    omen_tgp_guard.ko
rmmod omen_tgp_guard 2>/dev/null || true
insmod omen_tgp_guard.ko

# Сборка шла от root, и объектники остались его. После этого обычная сборка от
# своего пользователя падает на правах — возвращаем владельца по исходнику.
chown -R --reference=omen_tgp_guard.c . 2>/dev/null || true
echo "  модуль перезагружен"
echo "  state:     $(cat /sys/kernel/omen_tgp_guard/state)"
echo "  gpu_modes: $(cat /sys/kernel/omen_tgp_guard/gpu_modes 2>&1)"
echo
echo "=== журнал ядра ==="
journalctl -k --no-pager -n 20 | grep -F omen_tgp_guard | tail -6 | sed 's/^/  /'
