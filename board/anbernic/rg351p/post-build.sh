#!/usr/bin/env bash
# post-build.sh — вызывается Buildroot'ом после сборки rootfs, до genimage.
set -euo pipefail

BOARD_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# extlinux.conf — его читает команда sysboot из CONFIG_BOOTCOMMAND
# (см. board/anbernic/rg351p/uboot.fragment). Позволяет править bootargs
# (например добавить "nobridge") без пересборки U-Boot.
install -D -m 0644 "${BOARD_DIR}/extlinux.conf" "${TARGET_DIR}/boot/extlinux/extlinux.conf"

# Подсказка на устройстве: как управлять геймпадом без ПК.
install -D -m 0644 "${BOARD_DIR}/README-on-device.txt" "${TARGET_DIR}/root/README.txt"

# В linux.fragment выключен CONFIG_NET (на RG351P нет ни Wi-Fi, ни Ethernet),
# а значит нет и AF_UNIX. Без него busybox syslogd/klogd не могут создать
# /dev/log и падают при старте, а S40network безуспешно поднимает интерфейсы.
# Убираем эти init-скрипты, чтобы загрузка была чистой. Ядро при этом пишет
# в последовательную консоль ttyS2 — отладочный вывод никуда не девается.
# Если CONFIG_NET снова включить, скрипты просто не удалятся (их не будет в
# списке) либо можно удалить этот блок.
for s in S01syslogd S02klogd S40network S41ifplugd; do
  rm -f "${TARGET_DIR}/etc/init.d/${s}"
done

echo "post-build: extlinux.conf и README установлены в ${TARGET_DIR}, сеть отключена"
