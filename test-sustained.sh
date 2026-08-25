#!/usr/bin/env bash
#
# Длительная нагрузка под снятым лимитом. Вопрос опыта: ГДЕ УСТАНОВИТСЯ
# температура при 170 Вт, а не какой у неё максимум за минуту.
#
#     sudo ./test-sustained.sh [число_повторов]
#
# По умолчанию 5 повторов по 2048 токенов — при ожидаемых ~31 tok/s это около
# 5.5 минут непрерывной генерации плюс полминуты на загрузку модели. Чтобы
# продлить до четверти часа, передать 14.
#
# Смотрим три вещи:
#   1. кривую температуры — оседает или продолжает ползти;
#   2. отвечают ли автоматические вентиляторы на возросшую нагрузку;
#   3. держится ли мощность на 170 или карта сама её снижает.
#
# Безопасность: надзиратель следит за температурой и при TRIP_TEMP перестаёт
# подавать сигнал — разгон снимает ядро. Пороги от паспорта карты: целевая
# температура 87 °C, поэтому предупреждение на ней, а отключение выше.
set -u

REPS="${1:-5}"
S=/sys/kernel/omen_tgp_guard
: "${LLAMA:=$HOME/opt/llama-b10456}"
: "${MODEL:=$HOME/.lmstudio/models/unsloth/Qwen3.8-27B-GGUF/Qwen3.8-27B-UD-IQ3_S.gguf}"
STAMP=$(date +%H%M%S)
LOG=/tmp/omen-sustained-$STAMP.log
CSV=/tmp/omen-sustained-$STAMP.csv

WARN_TEMP=87
TRIP_TEMP=92

[ "$(id -u)" = 0 ] || { echo "нужен root: sudo $0"; exit 1; }
[ -d "$S" ] || { echo "модуль omen_tgp_guard не загружен"; exit 1; }

FAN=$(grep -l '^hp$' /sys/class/hwmon/*/name 2>/dev/null | head -1 | xargs -r dirname)
say() { echo "$*" | tee -a "$LOG"; }
gpu() { nvidia-smi --query-gpu="$1" --format=csv,noheader,nounits 2>/dev/null | tr -d ' '; }
rpm() { [ -n "$FAN" ] && echo "$(cat $FAN/fan1_input 2>/dev/null)/$(cat $FAN/fan2_input 2>/dev/null)"; }

feeder_pid=""; sampler_pid=""; bench_pid=""
cleanup() {
    for p in "$feeder_pid" "$sampler_pid" "$bench_pid"; do
        [ -n "$p" ] && kill "$p" 2>/dev/null
    done
    echo 0 > "$S/armed" 2>/dev/null
    say ""
    say "разгон снят, флаги: $(cat $S/gpu_modes 2>/dev/null)"
}
trap cleanup EXIT INT TERM

feeder() {
    while :; do
        t=$(gpu temperature.gpu)
        if [ -n "$t" ] && [ "$t" -ge "$TRIP_TEMP" ]; then
            echo "  !!! ${t}C >= ${TRIP_TEMP}C — прекращаю подавать сигнал, ядро снимет разгон" | tee -a "$LOG"
            return
        fi
        echo 1 > "$S/heartbeat" 2>/dev/null || return
        sleep 2
    done
}

say "журнал: $LOG"
say "нагрузка: -n 2048 -r $REPS  (ожидаемо ~$((2048 * REPS / 31 / 60)) мин непрерывной генерации)"
say "пороги: предупреждение ${WARN_TEMP}C, отключение ${TRIP_TEMP}C (целевая у карты 87C)"
say "до старта: $(gpu temperature.gpu)C, обороты $(rpm)"

# --- взвод -----------------------------------------------------------------
feeder & feeder_pid=$!
sleep 3
echo 1 > "$S/armed" 2>/dev/null
[ "$(cat $S/armed)" = "1" ] || { say "взвести не удалось"; exit 1; }
say "разгон взведён, флаги: $(cat $S/gpu_modes)"

# --- нагрузка и запись показаний -------------------------------------------
nvidia-smi --query-gpu=power.draw,clocks.sm,temperature.gpu,utilization.gpu \
    --format=csv,noheader,nounits -lms 1000 > "$CSV" 2>/dev/null & sampler_pid=$!

sudo -u mak env LD_LIBRARY_PATH="$LLAMA" "$LLAMA/llama-bench" \
    -m "$MODEL" --device Vulkan0 -ngl 99 -fa 1 -ctk q4_0 -ctv q4_0 \
    -p 0 -n 2048 -r "$REPS" > /tmp/sust-bench-$STAMP.txt 2>/dev/null & bench_pid=$!

# Отчёт о ходе каждые 30 секунд, пока идёт нагрузка.
while kill -0 "$bench_pid" 2>/dev/null; do
    sleep 30
    t=$(gpu temperature.gpu)
    say "  $(date +%H:%M:%S)  $(gpu power.draw) Вт | SM $(gpu clocks.sm) МГц | ${t}C | обороты $(rpm) | загрузка $(gpu utilization.gpu)%"
    [ -n "$t" ] && [ "$t" -ge "$WARN_TEMP" ] && say "    достигнута целевая температура карты"
done
wait "$bench_pid" 2>/dev/null; bench_pid=""
kill "$sampler_pid" 2>/dev/null; sampler_pid=""

say ""
say "результат llama-bench:"
grep -E 'tg2048|pp' /tmp/sust-bench-$STAMP.txt 2>/dev/null | sed 's/^/  /' | tee -a "$LOG"

# --- разбор кривой ----------------------------------------------------------
say ""
say "кривая под нагрузкой:"
python3 - "$CSV" <<'PY' | tee -a "$LOG"
import sys
rows=[]
for line in open(sys.argv[1], errors='ignore'):
    p=[x.strip() for x in line.split(',')]
    if len(p)<4: continue
    try: rows.append(tuple(float(x) for x in p))
    except ValueError: continue
busy=[r for r in rows if r[3] > 50]
if not busy:
    print("  нагрузка не поймана"); raise SystemExit
n=len(busy)
print(f"  выборок под нагрузкой: {n} (~{n} с)")
# профиль по четвертям, чтобы увидеть тренд
q=max(1, n//4)
for i in range(4):
    seg=busy[i*q:(i+1)*q] if i<3 else busy[3*q:]
    if not seg: continue
    pw=[r[0] for r in seg]; tp=[r[2] for r in seg]; sm=[r[1] for r in seg]
    print(f"  четверть {i+1}: мощность {sum(pw)/len(pw):6.1f} Вт | SM {sum(sm)/len(sm):5.0f} МГц | температура {sum(tp)/len(tp):4.1f}C (макс {max(tp):.0f})")
# Тренд считаем ВНУТРИ плато, а не от первой четверти к последней: первая
# четверть включает разогрев с холодной карты, и сравнение с ней измеряет
# прогрев, а не дрейф. На прогоне 2026-08-18 такая ошибка дала «+17.6C,
# продолжает расти», тогда как настоящий дрейф в плато был +0.59C.
tail = busy[-150:] if n >= 200 else busy[n//2:]
h = len(tail)//2
a = [r[2] for r in tail[:h]]; b = [r[2] for r in tail[h:]]
drift = sum(b)/len(b) - sum(a)/len(a)
print(f"  дрейф внутри плато (последние {len(tail)} с): {drift:+.2f}C")
print(f"  максимум температуры за прогон: {max(r[2] for r in busy):.0f}C")
if drift < 1.0:
    print("  ВЫВОД: температура установилась — разгон пригоден для долгих нагрузок")
elif drift < 3.0:
    print("  ВЫВОД: почти установилась, проверить на более длинном прогоне")
else:
    print("  ВЫВОД: продолжает расти — упрётся в порог, нужен подъём оборотов")
# Отдельно: сама ли карта снижает мощность, удерживая цель
pw_a = [r[0] for r in tail[:h]]; pw_b = [r[0] for r in tail[h:]]
give = sum(pw_a)/len(pw_a) - sum(pw_b)/len(pw_b)
if give > 2:
    print(f"  карта отдала {give:.1f} Вт, удерживая целевую температуру — это штатный GPU Boost")
PY
say ""
say "выборки: $CSV"
