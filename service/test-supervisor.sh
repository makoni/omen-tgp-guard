#!/usr/bin/env bash
# Проверка надзирателя ДО установки в автозагрузку. Запускать от root.
# Гоняет его 40 секунд, смотрит что взводится и что снимается при остановке.
set -u
# Путь от расположения скрипта, а не от текущего каталога: запускать будут по
# полному пути из-под sudo, и cd в чужой домашний каталог может не сработать.
H="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
S=/sys/kernel/omen_tgp_guard
[ "$(id -u)" = 0 ] || { echo "нужен root: sudo $0"; exit 1; }
[ -d "$S" ] || { echo "модуль не загружен"; exit 1; }

echo "  до старта: armed=$(cat $S/armed), флаги: $(cat $S/gpu_modes)"
"$H/omen-tgp-supervisor" > /tmp/sup-test.log 2>&1 &
SUP=$!
trap 'kill $SUP 2>/dev/null' EXIT

for i in 1 2 3 4; do
    sleep 5
    printf "  +%2dс: armed=%s | флаги: %s | %s\n" "$((i*5))" \
        "$(cat $S/armed)" "$(cat $S/gpu_modes)" "$(cat $S/state)"
done

echo "  --- проверяю, что смерть надзирателя снимает разгон ---"
kill -9 $SUP 2>/dev/null
for i in 1 2 3; do
    sleep 4
    printf "  +%2dс после kill -9: armed=%s | флаги: %s\n" "$((i*4))" \
        "$(cat $S/armed)" "$(cat $S/gpu_modes)"
done

echo "  --- журнал надзирателя ---"
sed 's/^/    /' /tmp/sup-test.log
