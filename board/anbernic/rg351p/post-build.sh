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

echo "post-build: extlinux.conf и README установлены в ${TARGET_DIR}"
