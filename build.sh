#!/usr/bin/env bash
#
# build.sh — локальная сборка образа rg351p-gamepad.
#
# Скрипт сам скачивает Buildroot нужной версии, подхватывает этот каталог как
# BR2_EXTERNAL и собирает output/images/sdcard.img.
#
# Использование:
#   ./build.sh              # всё: скачать Buildroot, сконфигурировать, собрать
#   ./build.sh config       # только конфигурация
#   ./build.sh build        # только сборка
#   ./build.sh menuconfig   # menuconfig Buildroot
#   ./build.sh linux-menuconfig   # menuconfig ядра (потом: ./build.sh save-linux)
#   ./build.sh save-linux   # сохранить конфиг ядра обратно в linux.fragment
#   ./build.sh clean        # удалить output/
#   ./build.sh distclean    # удалить output/, dl/, ccache/ и клон Buildroot
#
# Переменные:
#   BR_VERSION=2026.08.2   тег Buildroot
#   WORK=~/rg351p-work     где лежит клон Buildroot (по умолчанию ./work)
#   JOBS=$(nproc)          параллельность
#
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BR_VERSION="${BR_VERSION:-2026.08.2}"
WORK="${WORK:-$HERE/work}"
BR_DIR="$WORK/buildroot"
OUT="$HERE/output"
DL="$HERE/dl"
CC="$HERE/ccache"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
DEFCONFIG=rg351p_defconfig

MAKE_ARGS=(
	-C "$BR_DIR"
	BR2_EXTERNAL="$HERE"
	O="$OUT"
	BR2_DL_DIR="$DL"
	BR2_CCACHE_DIR="$CC"
)

die() { echo "ОШИБКА: $*" >&2; exit 1; }

check_host() {
	local missing=()
	for t in make gcc g++ git wget cpio rsync bc file patch perl tar unzip sed; do
		command -v "$t" >/dev/null 2>&1 || missing+=("$t")
	done
	[ ${#missing[@]} -eq 0 ] || die "не хватает: ${missing[*]}
Debian/Ubuntu: sudo apt-get install -y build-essential git wget cpio unzip rsync bc file patch perl tar libncurses-dev python3 python3-setuptools libssl-dev swig"
	python3 -c 'import sys; sys.exit(0 if sys.version_info[:2] >= (3, 8) else 1)' \
		|| die "нужен python3 >= 3.8"
}

fetch_buildroot() {
	if [ -d "$BR_DIR/.git" ]; then
		echo "Buildroot уже есть: $BR_DIR ($BR_VERSION)"
		return
	fi
	echo "Клонирую Buildroot $BR_VERSION в $BR_DIR ..."
	mkdir -p "$WORK"
	git clone --depth 1 --branch "$BR_VERSION" \
		https://gitlab.com/buildroot.org/buildroot.git "$BR_DIR"
}

do_config() {
	fetch_buildroot
	echo "make ${DEFCONFIG}"
	make "${MAKE_ARGS[@]}" "$DEFCONFIG"
	echo "Конфигурация: $OUT/.config"
}

do_build() {
	[ -f "$OUT/.config" ] || do_config
	check_host
	mkdir -p "$DL" "$CC"
	echo "Сборка в $JOBS потоков (первый раз — 30..60 минут)..."
	make "${MAKE_ARGS[@]}" -j"$JOBS"
	echo
	echo "ГОТОВО:"
	ls -l "$OUT"/images/sdcard.img* 2>/dev/null || true
	echo
	echo "Запись на microSD (вместо /dev/sdX подставьте своё устройство!):"
	echo "  gunzip -c $OUT/images/sdcard.img.gz | sudo dd of=/dev/sdX bs=4M status=progress conv=fsync"
}

case "${1:-all}" in
	all)      do_config; do_build ;;
	fetch)    fetch_buildroot ;;
	config)   do_config ;;
	build)    do_build ;;
	menuconfig)
		[ -f "$OUT/.config" ] || do_config
		make "${MAKE_ARGS[@]}" menuconfig
		;;
	linux-menuconfig)
		[ -f "$OUT/.config" ] || do_config
		make "${MAKE_ARGS[@]}" linux-menuconfig
		;;
	save-linux)
		make "${MAKE_ARGS[@]}" linux-update-defconfig >/dev/null 2>&1 || true
		cp "$OUT/build/linux-"*/.config /tmp/linux-full.config
		echo "Полный конфиг ядра: /tmp/linux-full.config"
		echo "Во фрагмент board/anbernic/rg351p/linux.fragment переносите только отличия."
		;;
	uboot-menuconfig)
		[ -f "$OUT/.config" ] || do_config
		make "${MAKE_ARGS[@]}" uboot-menuconfig
		;;
	graph-depends)
		make "${MAKE_ARGS[@]}" graph-depends || true
		;;
	clean)    rm -rf "$OUT"; echo "удалено $OUT" ;;
	distclean) rm -rf "$OUT" "$DL" "$CC" "$WORK"; echo "удалено всё" ;;
	*) sed -n '2,25p' "$0"; exit 1 ;;
esac
