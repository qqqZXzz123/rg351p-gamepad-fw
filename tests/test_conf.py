#!/usr/bin/env python3
"""Проверка /etc/rg351p-gamepad.conf и его соответствия дефолтам в C-демоне.

Запуск:  python3 tests/test_conf.py
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CONF = os.path.join(ROOT, "package", "rg351p-gamepad", "rg351p-gamepad.conf")
SRC = os.path.join(ROOT, "package", "rg351p-gamepad", "rg351p-gamepad.c")

# Имена кодов, которые понимает parse_code() в демоне
KNOWN_NAMES = set()
DIRECTIONS = {"up", "down", "left", "right"}
AXIS_SLOTS = {"left_x", "left_y", "right_x", "right_y"}

FAILS = []


def fail(msg):
    FAILS.append(msg)
    print("  FAIL:", msg)


def known_names_from_source():
    """Вытаскиваем таблицу имён из parse_code(), чтобы тест не расходился с кодом."""
    src = open(SRC, encoding="utf-8").read()
    block = src.split("static const struct { const char *n; __u16 c; } names[] = {")[1]
    block = block.split("};")[0]
    return set(re.findall(r'\{\s*"([A-Z0-9_]+)"', block))


def default_buttons_from_source():
    """Дефолтная таблица кнопок из default_map[]."""
    src = open(SRC, encoding="utf-8").read()
    block = src.split("default_map[] = {")[1].split("};")[0]
    out = {}
    for m in re.finditer(r"\{\s*([A-Z0-9_]+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\}", block):
        name, btn, dpad = m.group(1), int(m.group(2)), int(m.group(3))
        if btn:
            out[name] = btn
    return out


def main():
    KNOWN_NAMES.update(known_names_from_source())
    print("Имена кодов, известные демону: %d" % len(KNOWN_NAMES))
    if not KNOWN_NAMES:
        fail("не удалось разобрать таблицу имён в rg351p-gamepad.c")
        return 1

    lines = open(CONF, encoding="utf-8").read().splitlines()
    buttons = {}      # name -> номер
    dpads = {}        # name -> направление
    axis = {}         # слот -> код
    scalars = {}

    for n, raw in enumerate(lines, 1):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        key = parts[0]

        if key == "button":
            if len(parts) < 3:
                fail("строка %d: button требует код и номер" % n)
                continue
            name, num = parts[1], parts[2]
            if not name.startswith("0x") and name not in KNOWN_NAMES:
                fail("строка %d: неизвестное имя кода %s" % (n, name))
            if not num.isdigit() or not 1 <= int(num) <= 16:
                fail("строка %d: номер кнопки %s вне диапазона 1..16" % (n, num))
                continue
            if name in buttons:
                fail("строка %d: %s задана дважды" % (n, name))
            used = {v for v in buttons.values()}
            if int(num) in used:
                fail("строка %d: номер %s уже занят" % (n, num))
            buttons[name] = int(num)

        elif key == "dpad":
            if len(parts) < 3:
                fail("строка %d: dpad требует код и направление" % n)
                continue
            name, direction = parts[1], parts[2]
            if not name.startswith("0x") and name not in KNOWN_NAMES:
                fail("строка %d: неизвестное имя кода %s" % (n, name))
            if direction not in DIRECTIONS:
                fail("строка %d: направление %s (нужно up/down/left/right)" % (n, direction))
                continue
            if direction in dpads.values():
                fail("строка %d: направление %s уже занято" % (n, direction))
            dpads[name] = direction

        elif key == "axis":
            if len(parts) < 3:
                fail("строка %d: axis требует слот и код" % n)
                continue
            slot, name = parts[1], parts[2]
            if slot not in AXIS_SLOTS:
                fail("строка %d: неизвестный слот %s" % (n, slot))
                continue
            if not name.startswith("0x") and name not in KNOWN_NAMES:
                fail("строка %d: неизвестное имя кода %s" % (n, name))
            if len(parts) >= 6 and not all(p.lstrip("-").isdigit() for p in parts[3:6]):
                fail("строка %d: диапазон должен быть тремя числами" % n)
            if len(parts) >= 7 and parts[6] != "invert":
                fail("строка %d: 7-й параметр может быть только invert" % n)
            axis[slot] = name

        elif key in ("id_vendor", "id_product"):
            if len(parts) < 2 or not re.fullmatch(r"0x[0-9a-fA-F]{4}", parts[1]):
                fail("строка %d: %s должен быть вида 0x1209" % (n, key))
            scalars[key] = parts[1]

        elif key in ("manufacturer", "product", "device_name"):
            if len(parts) < 2:
                fail("строка %d: %s без значения" % (n, key))
            scalars[key] = parts[1]

        else:
            fail("строка %d: неизвестная директива %s" % (n, key))

    print("Кнопок в конфиге: %d, dpad: %d, осей: %d" % (len(buttons), len(dpads), len(axis)))

    # Все 4 слота осей должны быть описаны
    for slot in sorted(AXIS_SLOTS):
        if slot not in axis:
            fail("в конфиге нет оси %s" % slot)

    # D-pad должен покрывать все 4 направления
    for d in sorted(DIRECTIONS):
        if d not in dpads.values():
            fail("в конфиге нет направления dpad %s" % d)

    # Хотя бы 12 кнопок (A/B/X/Y + 4 шифта + select/start + 2 стика)
    if len(buttons) < 12:
        fail("слишком мало кнопок: %d" % len(buttons))

    # Дефолты в C должны совпадать с конфигом (иначе поведение без конфига
    # будет отличаться от поведения с конфигом).
    defaults = default_buttons_from_source()
    for name, num in sorted(defaults.items()):
        if name not in buttons:
            fail("default_map в C содержит %s, а конфига — нет" % name)
        elif buttons[name] != num:
            fail("расхождение: %s в C = %d, в конфиге = %d" % (name, num, buttons[name]))
    for name, num in sorted(buttons.items()):
        if name not in defaults:
            fail("конфиг содержит %s (кнопка %d), а default_map в C — нет" % (name, num))

    if FAILS:
        print("\nПРОВАЛЕНО проверок: %d" % len(FAILS))
        return 1
    print("\nВСЕ ПРОВЕРКИ КОНФИГА ПРОЙДЕНЫ")
    return 0


if __name__ == "__main__":
    sys.exit(main())
