#!/usr/bin/env bash
#
# Проверка снятия лимита мощности с замером до и после. Запускать от root:
#     sudo ./test-unlock.sh
#
# Порядок: замер при запертых 80 Вт -> взвод разгона -> тот же замер -> снятие.
#
# Безопасность здесь устроена так же, как будет в работе, и заодно проверяется по
# ходу дела: надзиратель в фоне подаёт heartbeat и следит за температурой. При
# перегреве он ПЕРЕСТАЁТ подавать сигнал, и разгон снимает ядро — то есть путь
# отказа тот самый, боевой, а не отдельная аварийная ветка. Если скрипт умрёт по
# любой причине, произойдёт то же самое.

set -u

S=/sys/kernel/omen_tgp_guard
LLAMA="${HOME_LLAMA:-}"
: "${LLAMA:=$HOME/opt/llama-b10456}"
: "${MODEL:=$HOME/.lmstudio/models/unsloth/Qwen3.8-27B-GGUF/Qwen3.8-27B-UD-IQ3_S.gguf}"
LOG=/tmp/omen-tgp-test-$(date +%H%M%S).log

WARN_TEMP=80
TRIP_TEMP=85

[ "$(id -u)" = 0 ] || { echo "нужен root: sudo $0"; exit 1; }
[ -d "$S" ] || { echo "модуль omen_tgp_guard не загружен"; exit 1; }
[ -f "$MODEL" ] || { echo "нет файла модели: $MODEL"; exit 1; }

say() { echo "$*" | tee -a "$LOG"; }
gpu() { nvidia-smi --query-gpu="$1" --format=csv,noheader,nounits 2>/dev/null | tr -d ' '; }

feeder_pid=""
cleanup() {
    [ -n "$feeder_pid" ] && kill "$feeder_pid" 2>/dev/null
    echo 0 > "$S/armed" 2>/dev/null
    say ""
    say "разгон снят, флаги: $(cat $S/gpu_modes 2>/dev/null)"
}
trap cleanup EXIT INT TERM

# Надзиратель: подаёт сигнал и прекращает это делать при перегреве.
feeder() {
    while :; do
        t=$(gpu temperature.gpu)
        if [ -n "$t" ] && [ "$t" -ge "$TRIP_TEMP" ]; then
            echo "  !!! ${t}C >= ${TRIP_TEMP}C — прекращаю подавать сигнал, ядро снимет разгон" | tee -a "$LOG"
            return
        fi
        [ -n "$t" ] && [ "$t" -ge "$WARN_TEMP" ] && echo "  предупреждение: ${t}C" | tee -a "$LOG"
        echo 1 > "$S/heartbeat" 2>/dev/null || return
        sleep 2
    done
}

# Замер: llama-bench плюс выборка мощности и частот под нагрузкой.
measure() {
    label="$1"
    say ""
    say "=== замер: $label ==="
    say "  power.limit=$(gpu power.limit) W  default=$(gpu power.default_limit) W  max=$(gpu power.max_limit) W"
    say "  флаги: $(cat $S/gpu_modes)"
    say "  температура до нагрузки: $(gpu temperature.gpu)C"

    ( sudo -u mak env LD_LIBRARY_PATH="$LLAMA" "$LLAMA/llama-bench" \
        -m "$MODEL" --device Vulkan0 -ngl 99 -fa 1 -ctk q4_0 -ctv q4_0 \
        -p 512 -n 128 -r 2 2>/dev/null | grep -E 'pp512|tg128' ) > /tmp/bench-$$.txt &
    bench_pid=$!

    sleep 25
    say "  под нагрузкой:"
    for i in 1 2 3; do
        say "    $(gpu power.draw) W | SM $(gpu clocks.sm) MHz | память $(gpu clocks.mem) MHz | $(gpu temperature.gpu)C | загрузка $(gpu utilization.gpu)%"
        sleep 6
    done

    wait $bench_pid
    say "  результат llama-bench:"
    sed 's/^/    /' /tmp/bench-$$.txt | tee -a "$LOG"
    rm -f /tmp/bench-$$.txt
}

say "журнал: $LOG"
say "модуль: $(cat $S/state)"

# ---------------------------------------------------------------- этап 1: до
measure "лимит заперт (как сейчас)"

# ------------------------------------------------------- этап 2: снять лимит
say ""
say "=== взвожу разгон ==="
feeder & feeder_pid=$!
sleep 3

if ! echo 1 > "$S/armed" 2>/dev/null; then
    say "  ОТКАЗ: взвести не удалось (см. journalctl -k)"
    exit 1
fi

say "  armed=$(cat $S/armed)  $(cat $S/state)"
say "  флаги после записи: $(cat $S/gpu_modes)"
say "  power.limit сразу после: $(gpu power.limit) W"

if [ "$(cat $S/armed)" != "1" ]; then
    say "  разгон не взвёлся — дальше идти незачем"
    exit 1
fi

# --------------------------------------------------------------- этап 3: после
measure "лимит снят"

# ------------------------------------- этап 4: проверка снятия по пропаже сигнала
say ""
say "=== проверяю, что ядро снимет разгон само ==="
kill "$feeder_pid" 2>/dev/null; feeder_pid=""
say "  надзиратель остановлен, ждём таймаут..."
sleep 8
say "  armed=$(cat $S/armed) (ожидалось 0)"
say "  флаги: $(cat $S/gpu_modes) (ожидалось ctgp=0 dtgp=0)"
say "  $(cat $S/state)"
say "  power.limit: $(gpu power.limit) W"

say ""
say "=== журнал ядра ==="
journalctl -k --no-pager -n 60 | grep -F omen_tgp_guard | tail -14 | sed 's/^/  /' | tee -a "$LOG"
say ""
say "итог сохранён в $LOG"
