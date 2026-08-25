#!/usr/bin/env bash
# Проверка сторожевого таймера. Ничего не пишет в прошивку: на этапе 1 модуль
# вместо WMI вызывает заглушку. Запускать от root:
#     sudo ./test-watchdog.sh
set -u

S=/sys/kernel/omen_tgp_guard
[ -d "$S" ] || { echo "модуль не загружен"; exit 1; }
[ "$(id -u)" = 0 ] || { echo "нужен root: sudo $0"; exit 1; }

ok=0; fail=0
check() { # описание, ожидание, факт
    if [ "$2" = "$3" ]; then
        printf '  ПРОЙДЕНО  %-46s %s\n' "$1" "$3"; ok=$((ok+1))
    else
        printf '  ПРОВАЛ    %-46s ожидалось %s, получено %s\n' "$1" "$2" "$3"; fail=$((fail+1))
    fi
}
field() { grep -oE "$1=[0-9]+" "$S/state" | cut -d= -f2; }

echo "состояние на входе: $(cat $S/state)"
echo

# 1. Взвести без свежего сигнала нельзя — это и есть защита от разгона без присмотра.
echo 1 > "$S/armed" 2>/dev/null
check "взвод без сигнала отклонён" 0 "$(cat $S/armed)"

# 2. С сигналом — взводится.
echo 1 > "$S/heartbeat"
echo 1 > "$S/armed" 2>/dev/null
check "взвод со свежим сигналом" 1 "$(cat $S/armed)"

# 3. Пока сигнал подаётся, разгон держится.
for i in 1 2 3 4 5 6; do echo 1 > "$S/heartbeat"; sleep 1; done
check "держится, пока сигнал идёт (6 с)" 1 "$(cat $S/armed)"

# 4. Главное: перестаём подавать сигнал — ядро должно снять разгон само.
trips_before=$(field trips)
echo "  ждём 8 с без сигнала (таймаут $(field timeout_ms) мс)..."
sleep 8
check "снят сам по пропаже сигнала" 0 "$(cat $S/armed)"
check "счётчик срабатываний вырос" "$((trips_before + 1))" "$(field trips)"

# 5. Ручное снятие тоже работает.
echo 1 > "$S/heartbeat"; echo 1 > "$S/armed" 2>/dev/null
echo 0 > "$S/armed"
check "снятие по запросу" 0 "$(cat $S/armed)"

echo
echo "состояние на выходе: $(cat $S/state)"
echo
echo "=== что модуль записал в журнал ядра ==="
journalctl -k --no-pager -n 40 2>/dev/null | grep -F omen_tgp_guard | tail -12 | sed 's/^/  /'
echo
echo "ИТОГ: пройдено $ok, провалено $fail"
[ "$fail" -eq 0 ] || exit 1
