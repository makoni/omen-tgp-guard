#!/usr/bin/env bash
# Установка службы снятия лимита мощности. Запускать от root:
#     sudo ./service/install.sh
#
# Что делает: ставит unit в /etc/systemd/system, включает в автозагрузку,
# запускает и проверяет результат. Файлы самой службы остаются в проекте —
# копируется только unit, чтобы правки в надзирателе подхватывались перезапуском
# без переустановки.
set -u
H="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[ "$(id -u)" = 0 ] || { echo "нужен root: sudo $0"; exit 1; }

# Unit собираем из шаблона: путь к проекту подставляем настоящий, чтобы
# репозиторий работал из любого каталога.
P="$(cd "$H/.." && pwd)"
sed "s|@PROJECT_DIR@|$P|g" "$H/omen-tgp-supervisor.service.in" \
    > /etc/systemd/system/omen-tgp-supervisor.service
chmod 644 /etc/systemd/system/omen-tgp-supervisor.service
systemctl daemon-reload
systemctl enable omen-tgp-supervisor.service
systemctl restart omen-tgp-supervisor.service
sleep 8

S=/sys/kernel/omen_tgp_guard
echo
echo "  служба: $(systemctl is-active omen-tgp-supervisor) / $(systemctl is-enabled omen-tgp-supervisor)"
if [ -d "$S" ]; then
    echo "  armed=$(cat $S/armed), флаги: $(cat $S/gpu_modes)"
    echo "  $(cat $S/state)"
else
    echo "  ВНИМАНИЕ: модуль не загружен"
fi
echo "  температура: $(nvidia-smi --query-gpu=temperature.gpu,power.draw --format=csv,noheader)"
echo
echo "  журнал службы:"
journalctl -u omen-tgp-supervisor --no-pager -n 8 | sed 's/^/    /'
echo
echo "  проверить потом:  systemctl status omen-tgp-supervisor"
echo "  выключить:        sudo systemctl disable --now omen-tgp-supervisor"
