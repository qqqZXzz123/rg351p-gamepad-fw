#!/usr/bin/env bash
#
# gen-gamepad-desc.sh — генерирует HID report descriptor в C-массив.
# Запускается автоматически из package/rg351p-gamepad/rg351p-gamepad.mk
# (переменная RG351P_GAMEPAD_DESC_C). Можно вызвать и руками:
#
#   ./gen-gamepad-desc.sh > gamepad_desc.h
#
# Раскладка отчёта (7 байт, interrupt IN) — та же, что в python-версии:
#   0 : кнопки 1..8    A B X Y L1 R1 L2 R2
#   1 : кнопки 9..16   Select Start L3 R3 Fn1 Fn2 Fn3 Fn4
#   2 : hat switch     0=N 1=NE 2=E 3=SE 4=S 5=SW 6=W 7=NW, 15 = neutral
#   3 : X   4 : Y      левый стик
#   5 : Z   6 : Rz     правый стик

set -euo pipefail

python3 - <<'PY'
def it(prefix, tag, data=b""):
    return bytes([prefix | (tag << 4) | len(data)]) + data

def n(v):
    return bytes([v & 0xFF]) if -128 <= v <= 255 else bytes([v & 0xFF, (v >> 8) & 0xFF])

P_MAIN, P_GLOBAL, P_LOCAL = 0x00, 0x04, 0x08
IN, OUT, COLL, ENDCOLL = 0x08, 0x09, 0x0A, 0x0C
UP, LMIN, LMAX, PMIN, PMAX, UEXP, UNIT, RSIZE, RCOUNT = 0, 1, 2, 3, 4, 5, 6, 7, 9
USAGE, UMIN, UMAX = 0x00, 0x01, 0x02
ABS, CONST = 0x02, 0x03

d = b""
d += it(P_GLOBAL, UP, n(0x01)) + it(P_LOCAL, USAGE, n(0x05)) + it(P_MAIN, COLL, n(0x01))
d += it(P_GLOBAL, UP, n(0x09)) + it(P_LOCAL, UMIN, n(1)) + it(P_LOCAL, UMAX, n(16))
d += it(P_GLOBAL, LMIN, n(0)) + it(P_GLOBAL, LMAX, n(1))
d += it(P_GLOBAL, RCOUNT, n(16)) + it(P_GLOBAL, RSIZE, n(1)) + it(P_MAIN, IN, n(ABS))
d += it(P_GLOBAL, UP, n(0x01)) + it(P_LOCAL, USAGE, n(0x39))
d += it(P_GLOBAL, LMIN, n(0)) + it(P_GLOBAL, LMAX, n(8))
d += it(P_GLOBAL, PMIN, n(0)) + it(P_GLOBAL, PMAX, n(7))
d += it(P_GLOBAL, UEXP, n(0)) + it(P_GLOBAL, UNIT, n(0))
d += it(P_GLOBAL, RCOUNT, n(1)) + it(P_GLOBAL, RSIZE, n(4)) + it(P_MAIN, IN, n(ABS))
d += it(P_LOCAL, UMIN, n(0)) + it(P_LOCAL, UMAX, n(0))
d += it(P_GLOBAL, LMIN, n(0)) + it(P_GLOBAL, LMAX, n(0))
d += it(P_GLOBAL, RCOUNT, n(1)) + it(P_GLOBAL, RSIZE, n(4)) + it(P_MAIN, IN, n(CONST))
for u in (0x30, 0x31, 0x32, 0x35):
    d += it(P_LOCAL, USAGE, n(u))
d += it(P_GLOBAL, LMIN, n(0)) + it(P_GLOBAL, LMAX, n(255))
d += it(P_GLOBAL, PMIN, n(0)) + it(P_GLOBAL, PMAX, n(255)) + it(P_GLOBAL, UNIT, n(0))
d += it(P_GLOBAL, RCOUNT, n(4)) + it(P_GLOBAL, RSIZE, n(8)) + it(P_MAIN, IN, n(ABS))
d += it(P_MAIN, ENDCOLL)

print("/* Сгенерировано gen-gamepad-desc.sh — не редактировать вручную. */")
print("#ifndef GAMEPAD_DESC_H")
print("#define GAMEPAD_DESC_H")
print("")
print("#define GAMEPAD_REPORT_LEN 7")
print("")
print("static const unsigned char gamepad_report_desc[] = {")
for i in range(0, len(d), 12):
    chunk = d[i:i + 12]
    print("\t" + " ".join("0x%02x," % b for b in chunk))
print("};")
print("")
print("#define GAMEPAD_REPORT_DESC_LEN %d" % len(d))
print("")
print("#endif /* GAMEPAD_DESC_H */")
PY
