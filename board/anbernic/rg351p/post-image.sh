#!/usr/bin/env bash
# post-image.sh — собирает sdcard.img через genimage.
#
# Не вызывает support/scripts/genimage.sh, а повторяет его аргументы сам:
# так скрипт не зависит от текущего каталога сборки (важно для BR2_EXTERNAL).
set -euo pipefail

BOARD_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
GENIMAGE_CFG="${BOARD_DIR}/genimage.cfg"

: "${BINARIES_DIR:?BINARIES_DIR не задан}"
: "${BUILD_DIR:?BUILD_DIR не задан}"

# rootfs.ext2 - настоящий файл (Buildroot всегда зовёт его так, даже для ext4;
# rootfs.ext4 - лишь симлинк, создаваемый хуком ROOTFS_EXT2_SYMLINK).
for f in u-boot-rockchip.bin rootfs.ext2 Image rk3326-anbernic-rg351p.dtb; do
	if [ ! -e "${BINARIES_DIR}/${f}" ]; then
		echo "post-image: в ${BINARIES_DIR} нет ${f}" >&2
		exit 1
	fi
done

ROOTPATH_TMP="$(mktemp -d)"
trap 'rm -rf "${ROOTPATH_TMP}"' EXIT

rm -rf "${BUILD_DIR}/genimage.tmp" "${BINARIES_DIR}/sdcard.img"

# Buildroot кладёт $(HOST_DIR)/bin в PATH, но берём абсолютный путь, если он есть.
GENIMAGE="genimage"
if [ -n "${HOST_DIR:-}" ] && [ -x "${HOST_DIR}/bin/genimage" ]; then
	GENIMAGE="${HOST_DIR}/bin/genimage"
fi

"${GENIMAGE}" \
	--rootpath "${ROOTPATH_TMP}" \
	--tmppath "${BUILD_DIR}/genimage.tmp" \
	--inputpath "${BINARIES_DIR}" \
	--outputpath "${BINARIES_DIR}" \
	--config "${GENIMAGE_CFG}"

(
	cd "${BINARIES_DIR}"
	sha256sum sdcard.img > sdcard.img.sha256
	gzip -kf sdcard.img
	sha256sum sdcard.img.gz > sdcard.img.gz.sha256
)

echo "post-image: готово"
ls -l "${BINARIES_DIR}"/sdcard.img* "${BINARIES_DIR}"/u-boot-rockchip.bin \
      "${BINARIES_DIR}"/Image "${BINARIES_DIR}"/*.dtb
