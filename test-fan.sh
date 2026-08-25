#!/usr/bin/env bash
# Проверка, работает ли подъём оборотов через hwmon от hp-wmi.
# Пишет с контролем ошибки и ждёт достаточно долго. Запускать от root.
set -u
D=$(grep -l '^hp$' /sys/class/hwmon/*/name 2>/dev/null | head -1 | xargs -r dirname)
[ -n "$D" ] || { echo "hwmon от hp-wmi не найден"; exit 1; }
[ "$(id -u)" = 0 ] || { echo "нужен root: sudo $0"; exit 1; }

rpm() { echo "$(cat $D/fan1_input)/$(cat $D/fan2_input)"; }
restore() { echo 2 > "$D/pwm1_enable" 2>/dev/null; echo "  режим возвращён в автоматический ($(cat $D/pwm1_enable))"; }
trap restore EXIT INT TERM

echo "  до: режим=$(cat $D/pwm1_enable), обороты=$(rpm)"
echo "  пишу 0 (максимум)..."
if echo 0 > "$D/pwm1_enable" 2>/tmp/fan-err.txt; then
    echo "    запись прошла без ошибки"
else
    echo "    ЗАПИСЬ ОТКЛОНЕНА: $(cat /tmp/fan-err.txt)"
fi
echo "  режим читается как: $(cat $D/pwm1_enable)  (0 = принято, 2 = откатилось)"

for s in 5 10 15 20 25 30; do
    sleep 5
    echo "    +${s}с: обороты=$(rpm), температура GPU=$(nvidia-smi --query-gpu=temperature.gpu --format=csv,noheader,nounits)C"
done

echo "  ошибки hp_wmi в журнале ядра:"
journalctl -k --no-pager -n 40 2>/dev/null | grep -iE 'hp_wmi|hp-wmi' | tail -5 | sed 's/^/    /' || echo "    нет"
