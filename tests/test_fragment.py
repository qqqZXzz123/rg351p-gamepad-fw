#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Статическая проверка фрагментов конфигурации ядра и U-Boot.

Исходники ядра здесь не нужны — проверяется только сам файл, зато мгновенно.
Смысл проверок ровно тот, ради которого CI потом сверяет фрагмент с .config:
merge_config.sh МОЛЧА выбрасывает строки, которые не могут примениться
(символа нет в Kconfig, он невидим из-за зависимостей или его кто-то select'ит).
Часть таких ситуаций видна сразу, по тексту фрагмента.

Запуск:  python3 tests/test_fragment.py
"""
import io
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BOARD = os.path.join(ROOT, 'board', 'anbernic', 'rg351p')

SET_RE = re.compile(r'^CONFIG_([A-Z0-9_]+)=(y|n|[0-9]+|0x[0-9a-fA-F]+|".*")$')
UNSET_RE = re.compile(r'^# CONFIG_([A-Z0-9_]+) is not set$')

ERRORS = []


def err(msg):
    ERRORS.append(msg)


def parse(path):
    """Возвращает (значения, порядок строк). Значение None == «is not set»."""
    vals = {}
    with io.open(path, encoding='utf-8') as f:
        raw = f.read()
    if '\r' in raw:
        err('%s: в файле есть переводы строк CRLF' % os.path.basename(path))
    for n, line in enumerate(raw.split('\n'), 1):
        if line != line.rstrip():
            err('%s:%d: пробелы в конце строки' % (os.path.basename(path), n))
        if not line or line.startswith('#'):
            m = UNSET_RE.match(line)
            if m:
                sym = m.group(1)
                if sym in vals and vals[sym] is not None:
                    err('%s:%d: %s одновременно включён и выключен'
                        % (os.path.basename(path), n, sym))
                vals.setdefault(sym, None)
            continue
        m = SET_RE.match(line)
        if not m:
            err('%s:%d: строка не похожа ни на CONFIG_X=…, ни на «# CONFIG_X is not set»: %r'
                % (os.path.basename(path), n, line))
            continue
        sym, value = m.group(1), m.group(2)
        if sym in vals:
            err('%s:%d: %s встречается дважды' % (os.path.basename(path), n, sym))
        vals[sym] = value
    return vals, raw


# ---------------------------------------------------------------------------
# linux.fragment
# ---------------------------------------------------------------------------
lk = os.path.join(BOARD, 'linux.fragment')
kv, kraw = parse(lk)

# 1. Обязательные символы. Без них образ не загрузится или не будет геймпадом.
REQUIRED_Y = [
    'ARCH_ROCKCHIP', 'MMC', 'MMC_BLOCK', 'MMC_DW', 'MMC_DW_ROCKCHIP',
    'EXT4_FS', 'EFI_PARTITION', 'DEVTMPFS', 'DEVTMPFS_MOUNT', 'CONFIGFS_FS',
    'SERIAL_8250', 'SERIAL_8250_CONSOLE', 'SERIAL_8250_DW', 'SERIAL_OF_PLATFORM',
    'PINCTRL_ROCKCHIP', 'GPIO_ROCKCHIP', 'I2C_RK3X', 'MFD_RK8XX_I2C',
    'REGULATOR_RK808', 'PHY_ROCKCHIP_INNO_USB2', 'EXTCON_USB_GPIO',
    'INPUT', 'INPUT_EVDEV', 'KEYBOARD_GPIO',
    'IIO', 'ROCKCHIP_SARADC', 'MULTIPLEXER', 'MUX_GPIO', 'IIO_MUX',
    'INPUT_JOYSTICK', 'JOYSTICK_ADC',
    'LEDS_GPIO', 'LEDS_TRIGGER_HEARTBEAT',
    'USB', 'USB_DWC2', 'USB_DWC2_DUAL_ROLE', 'USB_ROLE_SWITCH', 'USB_GADGET',
    'USB_LIBCOMPOSITE', 'USB_CONFIGFS', 'USB_CONFIGFS_F_HID', 'USB_F_HID',
    'DEBUG_INFO_NONE',
]
for sym in REQUIRED_Y:
    if kv.get(sym) != 'y':
        err('linux.fragment: CONFIG_%s должен быть =y (сейчас %r)'
            % (sym, kv.get(sym, 'НЕТ СТРОКИ')))

# 2. Модулей быть не должно — иначе в rootfs появится /lib/modules.
if kv.get('MODULES') is not None:
    err('linux.fragment: CONFIG_MODULES должен быть выключен')
mods = [s for s, v in kv.items() if v == 'm']
if mods:
    err('linux.fragment: при CONFIG_MODULES=n строки «=m» бессмысленны: %s'
        % ', '.join(mods))

# 3. Драйвер аналоговых стиков зависит от INPUT_JOYSTICK: если его нет,
#    строка CONFIG_JOYSTICK_ADC=y молча потеряется при olddefconfig.
if 'JOYSTICK_ADC' in kv and 'INPUT_JOYSTICK' not in kv:
    err('linux.fragment: JOYSTICK_ADC без INPUT_JOYSTICK не соберётся '
        '(в arm64 defconfig джойстики выключены)')

# 4. Скорость сборки (раздел 3.4 README): платформа одна, отладочной инфы нет.
if 'ARCH_ROCKCHIP' in kv and kv['ARCH_ROCKCHIP'] is None:
    err('linux.fragment: ARCH_ROCKCHIP оказался выключен — образ не загрузится')
plat_off = sorted(s for s, v in kv.items() if s.startswith('ARCH_') and v is None)
if len(plat_off) < 30:
    err('linux.fragment: выключено всего %d платформ ARCH_* — arm64 defconfig '
        'включает все ~42, ядро будет собираться заметно дольше' % len(plat_off))
if kv.get('DEBUG_INFO_NONE') != 'y':
    err('linux.fragment: DEBUG_INFO не отключён (нужен CONFIG_DEBUG_INFO_NONE=y)')
if kv.get('DEBUG_INFO') is not None:
    # DEBUG_INFO — bool без промпта, управляется выбором DEBUG_INFO_*;
    # строка «# CONFIG_DEBUG_INFO is not set» не доживёт до .config.
    err('linux.fragment: DEBUG_INFO нельзя выключить напрямую — '
        'ставьте CONFIG_DEBUG_INFO_NONE=y')

# 5. С выключенным CONFIG_NET эти символы невидимы, их строки не доживут до
#    .config и CI справедливо на это ругнётся.
if kv.get('NET') is None:
    for sym in ('WIRELESS', 'WLAN', 'BLUETOOTH', 'INET', 'IPV6', 'NETDEVICES',
                'AUDIT', 'NFS_FS', 'FAT_FS'):
        if sym in kv:
            err('linux.fragment: CONFIG_%s перечислен, но при CONFIG_NET=n '
                'символ невидим и строка не доживёт до .config' % sym)

# 6. Ничего из выключенного «ради скорости» не должно задеть нужное.
FORBIDDEN_OFF = ['USB_GADGET', 'USB_CONFIGFS', 'USB_F_HID', 'IIO', 'INPUT',
                 'MMC', 'EXT4_FS', 'CONFIGFS_FS', 'SERIAL_8250']
for sym in FORBIDDEN_OFF:
    if sym in kv and kv[sym] is None:
        err('linux.fragment: CONFIG_%s выключен, хотя без него устройство не работает' % sym)

# ---------------------------------------------------------------------------
# uboot.fragment
# ---------------------------------------------------------------------------
uk = os.path.join(BOARD, 'uboot.fragment')
uv, uraw = parse(uk)
for sym in ('ENV_IS_NOWHERE', 'USE_BOOTCOMMAND', 'CMD_BOOTI', 'CMD_SYSBOOT',
            'CMD_EXT4', 'FS_EXT4', 'PARTITION_TYPE_GUID'):
    if uv.get(sym) != 'y':
        err('uboot.fragment: CONFIG_%s должен быть =y (сейчас %r)'
            % (sym, uv.get(sym, 'НЕТ СТРОКИ')))
if uv.get('ENV_IS_IN_MMC', 'y') is not None:
    err('uboot.fragment: ENV_IS_IN_MMC из odroid-go2_defconfig затрёт наш GPT — '
        'его нужно явно выключить («# CONFIG_ENV_IS_IN_MMC is not set»)')
bc = uv.get('BOOTCOMMAND')
if not isinstance(bc, str) or 'sysboot' not in bc or 'extlinux.conf' not in bc:
    err('uboot.fragment: BOOTCOMMAND должен грузить extlinux.conf через sysboot')
if isinstance(bc, str) and 'distro_bootcmd' in bc:
    err('uboot.fragment: distro_bootcmd на PX30/RK3326 не существует '
        '(нет BOOTSTD_FULL/BOOTENV)')
if isinstance(bc, str) and 'rk3326-anbernic-rg351p.dtb' not in bc:
    err('uboot.fragment: в запасном пути загрузки нет имени нашего DTB')

# ---------------------------------------------------------------------------
print('linux.fragment: %d символов (%d включено, %d выключено)'
      % (len(kv), sum(1 for v in kv.values() if v is not None),
         sum(1 for v in kv.values() if v is None)))
print('uboot.fragment: %d символов' % len(uv))
if ERRORS:
    print()
    for e in ERRORS:
        print('ОШИБКА: ' + e)
    print('\nПРОВЕРКА ФРАГМЕНТОВ НЕ ПРОЙДЕНА (%d)' % len(ERRORS))
    sys.exit(1)
print('\nПРОВЕРКА ФРАГМЕНТОВ ПРОЙДЕНА')
