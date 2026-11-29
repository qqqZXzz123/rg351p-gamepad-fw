#!/usr/bin/env bash
#
# Быстрая локальная проверка linux.fragment:
#   1. что он вообще сливается с arm64 defconfig нужной версии ядра;
#   2. что КАЖДАЯ его строка доживает до итогового .config (ровно та же
#      проверка, которую CI делает в job `build` после получаса сборки);
#   3. что нужные устройству символы не потерялись;
#   4. сколько символов включено — грубая оценка времени сборки ядра.
#
# Использование:
#   tools/check-linux-fragment.sh /путь/к/исходникам/ядра [версия]
#
# Исходники ядра нужны только для чтения, но скрипт запускает в них
# `make defconfig`/`olddefconfig`, то есть меняет .config — указывайте
# отдельный клон (например, ~/.cache/ksrc).
#
set -euo pipefail

KSRC="${1:-}"
FRAG="$(cd "$(dirname "$0")/.." && pwd)/board/anbernic/rg351p/linux.fragment"
DEFCONFIG="$(cd "$(dirname "$0")/.." && pwd)/configs/rg351p_defconfig"

if [ -z "$KSRC" ] || [ ! -f "$KSRC/Makefile" ] || [ ! -d "$KSRC/scripts/kconfig" ]; then
  echo "нужен путь к распакованным исходникам ядра: $0 /path/to/linux" >&2
  exit 2
fi
KV="$(sed -n 's/^BR2_LINUX_KERNEL_CUSTOM_VERSION_VALUE=//p' "$DEFCONFIG" | tr -d '"')"
echo "ядро в defconfig: ${KV}, исходники: $KSRC"

cd "$KSRC"
make ARCH=arm64 defconfig >/dev/null
cp .config /tmp/fragcheck-base.config

# Так же это делает Buildroot: merge_config.sh + olddefconfig.
./scripts/kconfig/merge_config.sh -m .config "$FRAG" >/tmp/fragcheck-merge.log 2>&1
make ARCH=arm64 olddefconfig >/dev/null
cp .config /tmp/fragcheck-final.config

fail=0

echo
echo "=== 1. Каждая строка фрагмента должна дожить до .config ==="
while IFS= read -r line; do
  case "$line" in ''|'#'*) ;; esac
  grep -qxF -- "$line" /tmp/fragcheck-final.config || {
    echo "ПРОПАЛО: $line"
    fail=1
  }
done < <(grep -E '^(CONFIG_|# CONFIG_)' "$FRAG")
[ "$fail" = 0 ] && echo "ок: все $(grep -cE '^(CONFIG_|# CONFIG_)' "$FRAG") строк на месте"

echo
echo "=== 2. Критичные для устройства символы ==="
need() {
  got="$(grep -E "^CONFIG_$1=" /tmp/fragcheck-final.config || true)"
  if [ "$got" != "CONFIG_$1=$2" ]; then
    echo "ОШИБКА: ждали CONFIG_$1=$2, получили '${got:-ничего}'"
    fail=1
  else
    echo "ок: $got"
  fi
}
for s in ARCH_ROCKCHIP MMC_DW_ROCKCHIP EXT4_FS EFI_PARTITION CONFIGFS_FS \
         REGULATOR_RK808 MFD_RK8XX_I2C PHY_ROCKCHIP_INNO_USB2 EXTCON_USB_GPIO \
         USB_DWC2 USB_DWC2_DUAL_ROLE USB_GADGET USB_CONFIGFS USB_CONFIGFS_F_HID \
         USB_F_HID ROCKCHIP_SARADC IIO_MUX MUX_GPIO MULTIPLEXER JOYSTICK_ADC \
         KEYBOARD_GPIO INPUT_EVDEV LEDS_GPIO LEDS_TRIGGER_HEARTBEAT \
         DEVTMPFS DEVTMPFS_MOUNT SERIAL_8250 SERIAL_8250_DW SERIAL_OF_PLATFORM \
         PINCTRL_ROCKCHIP GPIO_ROCKCHIP I2C_RK3X POWER_RESET; do
  need "$s" y
done
# Модулей быть не должно — всё вшито.
if grep -q '^CONFIG_MODULES=y' /tmp/fragcheck-final.config; then
  echo "ОШИБКА: CONFIG_MODULES снова включён"; fail=1
fi

echo
echo "=== 3. Объём сборки (число включённых символов) ==="
for f in /tmp/fragcheck-base.config /tmp/fragcheck-final.config; do
  y=$(grep -c '=y$' "$f" || true)
  m=$(grep -c '=m$' "$f" || true)
  printf '%-32s =y %-6s =m %-6s всего %s\n' "$(basename "$f")" "$y" "$m" "$((y + m))"
done
echo "(=m в defconfig тоже компилируются, просто не линкуются в vmlinux)"

echo
if [ "$fail" = 0 ]; then
  echo "ФРАГМЕНТ ПРОШЁЛ ПРОВЕРКУ"
else
  echo "ФРАГМЕНТ НЕ ПРОШЁЛ ПРОВЕРКУ" >&2
  exit 1
fi
