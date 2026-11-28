#!/usr/bin/env python3
"""E2E-проверка C-демона rg351p-gamepad на искусственных uinput-устройствах.

Создаёт два uinput-устройства — «gpio-keys» (кнопки) и «adc-joystick» (оси),
запускает демон в режиме dry-run и проверяет, что он правильно собирает
HID-отчёт из evdev-событий.

Запуск (нужен доступ к /dev/uinput):
    sudo -n python3 tests/test_c_daemon.py
"""
import ctypes
import fcntl
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "package", "rg351p-gamepad", "rg351p-gamepad.c")
CONF = os.path.join(ROOT, "package", "rg351p-gamepad", "rg351p-gamepad.conf")
UINPUT = "/dev/uinput"

EV_SYN, EV_KEY, EV_ABS = 0x00, 0x01, 0x03
SYN_REPORT = 0
ABS_CNT = 64
UINPUT_MAX_NAME_SIZE = 80

# коды из include/uapi/linux/input-event-codes.h
KEY = {
    "BTN_SOUTH": 0x130, "BTN_EAST": 0x131, "BTN_NORTH": 0x133, "BTN_WEST": 0x134,
    "BTN_TL": 0x136, "BTN_TR": 0x137, "BTN_TL2": 0x138, "BTN_TR2": 0x139,
    "BTN_SELECT": 0x13a, "BTN_START": 0x13b, "BTN_MODE": 0x13c,
    "BTN_THUMBL": 0x13d, "BTN_THUMBR": 0x13e,
    "BTN_DPAD_UP": 0x220, "BTN_DPAD_DOWN": 0x221,
    "BTN_DPAD_LEFT": 0x222, "BTN_DPAD_RIGHT": 0x223,
    "KEY_VOLUMEUP": 0x73, "KEY_VOLUMEDOWN": 0x72,
}
ABS = {"ABS_X": 0x00, "ABS_Y": 0x01, "ABS_RX": 0x03, "ABS_RY": 0x04}

EVENT_FMT = "@llHHi"          # struct input_event
EVENT_SIZE = struct.calcsize(EVENT_FMT)

UI_SET_EVBIT = 0x40045564
UI_SET_KEYBIT = 0x40045565
UI_SET_ABSBIT = 0x40045567
UI_DEV_CREATE = 0x5501
UI_DEV_DESTROY = 0x5502

FAILS = []


def log(msg):
    print(msg, flush=True)


def check(cond, msg):
    if cond:
        log("  ok: %s" % msg)
    else:
        FAILS.append(msg)
        log("  FAIL: %s" % msg)


def build_binary(path):
    log("Собираю демон хостовым gcc...")
    subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-I",
                    os.path.dirname(SRC), "-o", path, SRC], check=True)


class UinputDev:
    def __init__(self, name, keys=(), axes=(), vendor=0x1209, product=0x3510):
        self.fd = os.open(UINPUT, os.O_WRONLY | os.O_NONBLOCK)
        fcntl.ioctl(self.fd, UI_SET_EVBIT, EV_KEY)
        fcntl.ioctl(self.fd, UI_SET_EVBIT, EV_ABS)
        fcntl.ioctl(self.fd, UI_SET_EVBIT, EV_SYN)
        for k in keys:
            fcntl.ioctl(self.fd, UI_SET_KEYBIT, k)
        for a in axes:
            fcntl.ioctl(self.fd, UI_SET_ABSBIT, a)
        # struct uinput_user_dev
        buf = name.encode()[:UINPUT_MAX_NAME_SIZE - 1].ljust(UINPUT_MAX_NAME_SIZE, b"\0")
        buf += struct.pack("@HHHH", 0x19, vendor, product, 1)   # BUS_VIRTUAL
        buf += struct.pack("@i", 0)                             # ff_effects_max
        absmax = [0] * ABS_CNT
        for a in axes:
            absmax[a] = 1023
        buf += struct.pack("@%di" % ABS_CNT, *absmax)
        buf += struct.pack("@%di" % ABS_CNT, *([0] * ABS_CNT))   # absmin
        buf += struct.pack("@%di" % ABS_CNT, *([8] * ABS_CNT))   # absfuzz
        buf += struct.pack("@%di" % ABS_CNT, *([8] * ABS_CNT))   # absflat
        os.write(self.fd, buf)
        fcntl.ioctl(self.fd, UI_DEV_CREATE)
        time.sleep(0.2)

    def emit(self, ev_type, code, value):
        now = time.time()
        os.write(self.fd, struct.pack(EVENT_FMT, int(now), int((now % 1) * 1e6),
                                     ev_type, code, value))

    def sync(self):
        self.emit(EV_SYN, SYN_REPORT, 0)

    def close(self):
        try:
            fcntl.ioctl(self.fd, UI_DEV_DESTROY)
        except OSError:
            pass
        os.close(self.fd)


def find_event(name, timeout=5.0):
    end = time.time() + timeout
    while time.time() < end:
        for path in sorted(glob.glob("/dev/input/event*")):
            try:
                fd = os.open(path, os.O_RDONLY)
            except OSError:
                continue
            try:
                buf = ctypes.create_string_buffer(256)
                # EVIOCGNAME возвращает длину строки, а не 0
                fcntl.ioctl(fd, 0x81004506, buf)
                if buf.value.decode() == name:
                    return path
            except OSError:
                pass
            finally:
                os.close(fd)
        time.sleep(0.2)
    return None


def main():
    if not os.path.exists(UINPUT):
        log("SKIP: нет %s (в песочнице uinput недоступен)" % UINPUT)
        return 0
    if not os.access(UINPUT, os.W_OK):
        log("SKIP: %s недоступен на запись — запустите через sudo" % UINPUT)
        return 0

    workdir = tempfile.mkdtemp(prefix="rg351p-e2e-")
    binary = os.path.join(workdir, "rg351p-gamepad")
    watchdog = threading.Timer(90, lambda: (log("ТАЙМАУТ ТЕСТА"), os._exit(1)))
    watchdog.daemon = True
    watchdog.start()

    try:
        build_binary(binary)

        log("Создаю uinput-устройства...")
        keys = UinputDev("gpio-keys", keys=list(KEY.values()))
        joy = UinputDev("adc-joystick", axes=list(ABS.values()))

        p_keys = find_event("gpio-keys")
        p_joy = find_event("adc-joystick")
        check(bool(p_keys), "нашлось устройство gpio-keys: %s" % p_keys)
        check(bool(p_joy), "нашлось устройство adc-joystick: %s" % p_joy)
        if not (p_keys and p_joy):
            return 1

        log("Запускаю демон (dry-run)...")
        proc = subprocess.Popen(
            [binary, "-d", "-v", "-g", "-t", "100", "-w", "10", "-M", CONF],
            stderr=subprocess.PIPE, stdout=subprocess.DEVNULL, text=True)

        captured = []

        def reader():
            for chunk in iter(lambda: proc.stderr.read(1), ""):
                captured.append(chunk)

        t = threading.Thread(target=reader, daemon=True)
        t.start()

        # ждём, пока демон откроет оба устройства
        deadline = time.time() + 15
        while time.time() < deadline:
            text = "".join(captured)
            if text.count("+ /dev/input/event") >= 2:
                break
            time.sleep(0.2)
        text = "".join(captured)
        check(text.count("+ /dev/input/event") >= 2,
              "демон открыл оба устройства:\n%s" %
              "\n".join(l for l in text.splitlines() if "+ /dev/input" in l))

        log("Эмулирую нажатия...")
        keys.emit(EV_KEY, KEY["BTN_SOUTH"], 1)     # кнопка 1
        keys.emit(EV_KEY, KEY["BTN_DPAD_UP"], 1)   # hat = 0 (N)
        keys.sync()
        joy.emit(EV_ABS, ABS["ABS_X"], 1023)       # максимум -> 255
        # Ядро душит события в пределах fuzz (в uinput выставлен 8), поэтому
        # сначала уводим ось от начального нуля, потом в минимум.
        joy.emit(EV_ABS, ABS["ABS_Y"], 1023)
        joy.sync()
        time.sleep(0.2)
        joy.emit(EV_ABS, ABS["ABS_Y"], 0)          # минимум -> 1
        joy.emit(EV_ABS, ABS["ABS_RX"], 511)       # центр -> 128
        joy.sync()
        time.sleep(1.0)

        text = "".join(captured)
        reports = [l.strip() for l in text.replace("\r", "\n").split("\n")
                   if "btn=" in l]
        check(bool(reports), "демон печатает отчёты")
        last = reports[-1] if reports else ""
        log("  последний отчёт: %s" % last)

        m = re.search(r"btn=([0-9a-f]{4}) hat=\s*(\d+) axes=\s*(\d+)\s+(\d+)\s+(\d+)\s+(\d+)",
                      last)
        check(bool(m), "отчёт разобран")
        if m:
            btn, hat, ax, ay, az, arz = m.group(1), int(m.group(2)), *(int(x) for x in m.groups()[2:])
            check(btn == "0001", "BTN_SOUTH -> бит 0 (btn=%s)" % btn)
            check(hat == 0, "DPAD_UP -> hat 0 (hat=%d)" % hat)
            check(ax == 255, "ABS_X=1023 -> 255 (получено %d)" % ax)
            check(ay == 1, "ABS_Y=0 -> 1 (получено %d)" % ay)
            check(az == 128, "ABS_RX=511 -> 128 (получено %d)" % az)

        log("Эмулирую отпускание...")
        keys.emit(EV_KEY, KEY["BTN_SOUTH"], 0)
        keys.emit(EV_KEY, KEY["BTN_DPAD_UP"], 0)
        keys.sync()
        joy.emit(EV_ABS, ABS["ABS_X"], 511)
        joy.emit(EV_ABS, ABS["ABS_Y"], 511)
        joy.sync()
        time.sleep(0.6)
        text = "".join(captured)
        reports = [l.strip() for l in text.replace("\r", "\n").split("\n")
                   if "btn=" in l]
        last = reports[-1] if reports else ""
        log("  последний отчёт: %s" % last)
        m = re.search(r"btn=([0-9a-f]{4}) hat=\s*(\d+) axes=\s*(\d+)\s+(\d+)", last)
        check(bool(m) and m.group(1) == "0000", "кнопка отпущена (btn=%s)" %
              (m.group(1) if m else "?"))
        check(bool(m) and int(m.group(2)) == 15, "hat в нейтрали = 15 (получено %s)" %
              (m.group(2) if m else "?"))

        log("Останавливаю демон...")
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
        check(proc.returncode == 0, "демон завершился cleanly (rc=%s)" % proc.returncode)

        keys.close()
        joy.close()
    finally:
        watchdog.cancel()
        shutil.rmtree(workdir, ignore_errors=True)

    if FAILS:
        log("\nПРОВАЛЕНО: %d" % len(FAILS))
        return 1
    log("\nE2E-ТЕСТ C-ДЕМОНА ПРОЙДЕН")
    return 0


if __name__ == "__main__":
    sys.exit(main())
