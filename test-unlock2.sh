#!/usr/bin/env bash
#
# Замер снятия лимита, версия 2. Исправлены два изъяна первой:
#
#   1. Нагрузка была слишком короткой — около 15 секунд полезной работы GPU, из
#      которых бюджет ватт прошивка могла и не успеть поднять. Теперь генерация
#      идёт -n 512 -r 3, это примерно 75 секунд непрерывной работы.
#   2. Показания снимались по фиксированным отметкам и попадали в загрузку
#      модели. Теперь пишем каждую секунду всё время прогона в отдельный файл, а
#      потом считаем по нему максимум и среднее ПОД НАГРУЗКОЙ (загрузка > 50%).
#
# Главный вопрос опыта: упирается ли потребление в 80 Вт или уходит выше.
#
#     sudo ./test-unlock2.sh
set -u

S=/sys/kernel/omen_tgp_guard
: "${LLAMA:=$HOME/opt/llama-b10456}"
: "${MODEL:=$HOME/.lmstudio/models/unsloth/Qwen3.8-27B-GGUF/Qwen3.8-27B-UD-IQ3_S.gguf}"
STAMP=$(date +%H%M%S)
LOG=/tmp/omen-tgp2-$STAMP.log

# Пороги подобраны по паспорту карты, а не на глаз. Целевая температура нашей
# RTX 5080 Laptop — 87 °C: карта САМА к ней стремится и у неё плавно снижает
# частоты, это её штатный режим, а не авария. Поэтому:
#   - предупреждение на 87 — просто отметка в журнале, что дошли до цели;
#   - отключение на 92 — выше цели, чтобы сторож ловил только ненормальное и не
#     воевал с собственным алгоритмом карты.
# Прежние 80/85 были ошибкой: они НИЖЕ целевой, то есть срабатывали бы на
# совершенно штатной длительной работе и отнимали производительность зря.
# Аппаратное тепловое замедление у карты своё и от нас не зависит: счётчик
# HW Thermal Slowdown за всю жизнь машины = 0 мкс.
WARN_TEMP=87
TRIP_TEMP=92

# ВЕНТИЛЯТОРЫ: подъём через hwmon НЕ РАБОТАЕТ на нашем ядре — проверено
# 2026-08-18 скриптом test-fan.sh. Запись 0 в pwm1_enable принимается, режим
# перечитывается как 0, ошибок в журнале нет — а обороты стоят на 1920/2100 все
# 30 секунд наблюдения. Причина: управление вентиляторами в hp-wmi привязано к
# семейству victus_s, а нашей платы 8D87 в списке модуля ядра 7.0 нет (ручного
# режима поэтому тоже нет — файл pwm1 не создаётся).
#
# Функции оставлены только для чтения оборотов. Если понадобится реальный
# подъём — делать своим модулем через WMI 0x27 (HPWMI_FAN_SPEED_MAX_SET_QUERY),
# как мы сделали с 0x10. Но сначала стоит измерить, нужен ли он вообще: при
# 170 Вт и автоматических вентиляторах температура за 75 с дошла лишь до 80 °C,
# а карта целится в 87.
FAN_HWMON=$(grep -l '^hp$' /sys/class/hwmon/*/name 2>/dev/null | head -1 | xargs -r dirname)
fan_rpm()  { [ -n "$FAN_HWMON" ] && echo "$(cat $FAN_HWMON/fan1_input 2>/dev/null)/$(cat $FAN_HWMON/fan2_input 2>/dev/null)"; }

[ "$(id -u)" = 0 ] || { echo "нужен root: sudo $0"; exit 1; }
[ -d "$S" ] || { echo "модуль не загружен"; exit 1; }

say() { echo "$*" | tee -a "$LOG"; }
gpu() { nvidia-smi --query-gpu="$1" --format=csv,noheader,nounits 2>/dev/null | tr -d ' '; }

feeder_pid=""; sampler_pid=""
cleanup() {
    [ -n "$feeder_pid" ] && kill "$feeder_pid" 2>/dev/null
    [ -n "$sampler_pid" ] && kill "$sampler_pid" 2>/dev/null
    echo 0 > "$S/armed" 2>/dev/null
    say ""
    say "разгон снят, флаги: $(cat $S/gpu_modes 2>/dev/null)"
}
trap cleanup EXIT INT TERM

feeder() {
    while :; do
        t=$(gpu temperature.gpu)
        if [ -n "$t" ] && [ "$t" -ge "$TRIP_TEMP" ]; then
            echo "  !!! ${t}C — прекращаю подавать сигнал, ядро снимет разгон" | tee -a "$LOG"
            return
        fi
        echo 1 > "$S/heartbeat" 2>/dev/null || return
        sleep 2
    done
}

# Непрерывная запись показаний, раз в секунду, всё время прогона.
sampler() {
    nvidia-smi --query-gpu=power.draw,clocks.sm,clocks.mem,temperature.gpu,utilization.gpu \
        --format=csv,noheader,nounits -lms 1000 > "$1" 2>/dev/null
}

# Итоги по файлу выборок, только там где GPU реально загружен.
summarize() {
    python3 - "$1" <<'PY'
import sys
rows=[]
for line in open(sys.argv[1], errors='ignore'):
    p=[x.strip() for x in line.split(',')]
    if len(p) < 5: continue
    try: rows.append(tuple(float(x) for x in p))
    except ValueError: continue
busy=[r for r in rows if r[4] > 50]
print(f"    всего выборок {len(rows)}, под нагрузкой (>50%) {len(busy)}")
if not busy:
    print("    ПОД НАГРУЗКОЙ НИ ОДНОЙ ВЫБОРКИ — нагрузка не поймана")
    raise SystemExit
pw=[r[0] for r in busy]; sm=[r[1] for r in busy]; tp=[r[3] for r in busy]
print(f"    мощность:  макс {max(pw):6.1f} Вт   среднее {sum(pw)/len(pw):6.1f} Вт")
print(f"    частота SM: макс {max(sm):6.0f} МГц  среднее {sum(sm)/len(sm):6.0f} МГц")
print(f"    температура: макс {max(tp):4.0f}°C")
PY
}

run_phase() {
    label="$1"; tag="$2"
    smp=/tmp/omen-tgp2-$STAMP-$tag.csv
    say ""
    say "=== $label ==="
    say "  флаги: $(cat $S/gpu_modes)"
    sampler "$smp" & sampler_pid=$!

    sudo -u mak env LD_LIBRARY_PATH="$LLAMA" "$LLAMA/llama-bench" \
        -m "$MODEL" --device Vulkan0 -ngl 99 -fa 1 -ctk q4_0 -ctv q4_0 \
        -p 512 -n 512 -r 3 2>/dev/null | grep -E 'pp512|tg512' | sed 's/^/    /' | tee -a "$LOG"

    kill "$sampler_pid" 2>/dev/null; sampler_pid=""
    say "  обороты вентиляторов в конце фазы: $(fan_rpm)"
    say "  показания под нагрузкой:"
    summarize "$smp" | tee -a "$LOG"
}

say "журнал: $LOG"
say "нагрузка: -n 512 -r 3, это около 75 секунд непрерывной генерации на фазу"

run_phase "лимит заперт" "locked"

say ""
say "=== взвожу разгон ==="
say "  обороты вентиляторов перед взводом: $(fan_rpm)"

feeder & feeder_pid=$!
sleep 3
echo 1 > "$S/armed" 2>/dev/null
say "  armed=$(cat $S/armed), флаги: $(cat $S/gpu_modes)"
[ "$(cat $S/armed)" = "1" ] || { say "  взвести не удалось"; exit 1; }

# Гипотеза первая: демон Dynamic Boost сдался при загрузке и уведомление не слушает.
say "  перезапускаю nvidia-powerd, чтобы он перечитал бюджет..."
systemctl restart nvidia-powerd 2>/dev/null && say "  перезапущен" || say "  перезапустить не удалось"
sleep 4
say "  флаги после перезапуска: $(cat $S/gpu_modes)"

run_phase "лимит снят" "unlocked"

say ""
say "=== сторож ==="
kill "$feeder_pid" 2>/dev/null; feeder_pid=""
sleep 8
say "  armed=$(cat $S/armed), флаги: $(cat $S/gpu_modes), $(cat $S/state)"
say ""
say "выборки: /tmp/omen-tgp2-$STAMP-locked.csv и -unlocked.csv"
