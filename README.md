# rg351p-gamepad-fw — минимальный Buildroot-дистрибутив «RG351P как USB-геймпад»

Отдельный самодостаточный проект (BR2_EXTERNAL-дерево для Buildroot). Единственная
задача получившейся прошивки — включить Anbernic RG351P (RK3326) в ПК и работать
USB HID-геймпадом. Никаких эмуляторов, оболочек, сети и графики в образе нет.

Собственный репозиторий: скопируйте этот каталог в корень нового git-репозитория —
`.github/workflows/build.yml` уже на месте, образ соберётся в GitHub Actions.

---

## 1. Что получается на выходе

`output/images/sdcard.img.gz` — образ microSD целиком:

| Смещение | Содержимое | Откуда |
|---|---|---|
| 32K | `u-boot-rockchip.bin` (idbloader.img + u-boot.itb с BL31) | U-Boot 2025.07, `odroid-go2_defconfig` + `bin/rk33/rk3326_bl31_v1.37.elf` из rkbin |
| 16M | раздел `rootfs`, ext4, GPT | Buildroot |

Внутри rootfs:

```
/boot/Image                            ядро 6.12.22, собрано без CONFIG_MODULES
/boot/rk3326-anbernic-rg351p.dtb       наш DTS (см. §5)
/boot/extlinux/extlinux.conf           запасной путь загрузки
/usr/bin/rg351p-gamepad                весь userspace геймпада (~40 КБ, только libc)
/etc/rg351p-gamepad.conf               маппинг кнопок/осей, правится без пересборки
/etc/init.d/S90rg351p-gamepad          автозапуск
/root/README.txt                       памятка на устройстве
```

Размер rootfs — единицы мегабайт: busybox + один бинарник.

---

## 2. Чем это отличается от варианта на ROCKNIX

| | ROCKNIX-пакет (`../distro/rocknix/`) | этот проект |
|---|---|---|
| Основа | полный игровой дистрибутив (~2 ГБ) | Buildroot с нуля, ~64 МБ |
| Ядро | их 6.x с 27 патчами | чистый мейнлайн 6.12.22 + наш фрагмент |
| DTS | их `rk3326-anbernic-rg351m` (роль USB уже переключается в dtsi) | **свой** `rk3326-anbernic-rg351p.dts` |
| Бэкенд гаджета | f_hid **или** FunctionFS (на стоковом образе f_hid нет) | только f_hid — ядро наше, `CONFIG_USB_CONFIGFS_F_HID=y` |
| Демон | Python (~1000 строк) | C (~800 строк), ноль зависимостей |
| Экран | работает | выключен (DRM не собран) |
| Назначение | режим геймпада добавлен к игровой консоли | консоль **и есть** геймпад |

Оба варианта дают на ПК одно и то же устройство: HID-джойстик, который Steam Input
определяет как Generic Controller.

---

## 3. Сборка

### 3.1 GitHub Actions (основной способ)

`.github/workflows/build.yml` — два задания.

**1. `check` (3–5 минут)** — всё, что можно проверить без сборки:

* `gamepad_desc.h` не разошёлся с `tools/gen-gamepad-desc.sh`;
* демон собирается хостовым `gcc -O2 -Wall -Wextra -Werror -std=gnu11`;
* `bash -n` / `sh -n` для всех скриптов;
* `tests/test_fragment.py` — статическая проверка `linux.fragment` и
  `uboot.fragment`: синтаксис каждой строки, обязательные символы, отсутствие
  `=m`, ровно одна платформа `ARCH_*`, `DEBUG_INFO` отключён, `distro_bootcmd`
  не используется, и ничто из блока «ускорение» не задело нужное;
* `tests/test_conf.py` — разбор `rg351p-gamepad.conf`: все имена кодов известны
  демону, номера кнопок в диапазоне 1..16 и не дублируются, 4 слота осей и 4
  направления hat на месте, и **дефолтная таблица в C совпадает с конфигом**;
* `tests/test_c_daemon.py` — E2E: два uinput-устройства (`gpio-keys` и
  `adc-joystick`) → демон → HID-отчёт (кнопки в биты, оси в 0..255, hat в 0..15,
  корректное завершение по SIGTERM);
* **внешние версии существуют**: архив ядра на cdn.kernel.org, `odroid-go2_defconfig`
  в теге u-boot, `rk3326-anbernic-rg351m.dtsi` в ядре и BL31 — именно в том коммите
  rkbin, который закрепил Buildroot (`ROCKCHIP_RKBIN_VERSION`);
* **раскладка DTS правильная**: файл обязан лежать в подкаталоге вендора
  (`dts/rockchip/...`), в defconfig должен быть `BR2_LINUX_KERNEL_CUSTOM_DTS_DIR`
  и не должно быть deprecated-`CUSTOM_DTS_PATH`, а `#include` внутри DTS — без
  префикса `rockchip/`. Начиная с ядра 6.12 kbuild не умеет собирать DTB из
  файла, лежащего прямо в `arch/arm64/boot/dts/`, — именно так падал прогон
  46172241243 (`No rule to make target 'arch/arm64/boot/dts/….dtb'`);
* **DTS компилируется** `cpp` + `dtc` против реального дерева ядра v6.12.22
  (sparse-клон `gregkh/linux`, файл раскладывается `rsync` ровно так же, как это
  делает Buildroot), без единого предупреждения по нашему файлу, а в
  получившемся DTB проверяются `dr_mode`, `otg-port`/`host-port`,
  `#io-channel-cells` у `io-channel-mux`, отсутствие `always-on` у `usb_midu`
  и ровно 23 узла `linux,code`. Получившийся DTB байт в байт совпадает с тем,
  что собирает kbuild ядра.

**2. `build`** — клонирует Buildroot, сначала прогоняет **`linux-configure`** и
сверяет получившийся `.config` ядра с `linux.fragment` (это минуты, и именно
здесь ловятся символы, которые `merge_config.sh` молча выбросил), а затем
собирает образ **в четыре отдельных шага** (`rockchip-rkbin` → `uboot` → `linux`
→ всё остальное), поэтому по имени упавшего шага сразу видно, что именно
сломалось. Весь вывод пишется в
`/tmp/br-build.log`; при ошибке отдельный шаг печатает последние 250 строк, все
строки с `error:`/`Error N`/`No space left`, список последних собиравшихся
пакетов и `df -h`, а сам лог выкладывается артефактом **`build-log`**.

Кэши `dl/` и `ccache/` **раздельные**: архив загрузок меняется редко (ключ — хеш
конфигурации), а ccache сохраняется каждый прогон (в ключ добавлены `run_id` и
`run_attempt`, поэтому `cache/save` не спотыкается о «Cache already exists»).
Оба — через `actions/cache/save` с `if: always()` и `continue-on-error`, иначе
после падения каждый повтор заново качал бы тулчейн, ядро и rkbin (~2–3 ГБ).
`BR2_CCACHE_INITIAL_SETUP="--max-size=1G"` ограничивает ccache: дефолт ccache —
5 ГБ, а диск на раннере не резиновый.

Затем проверяется результат:

* в rootfs есть ядро, DTB, extlinux, демон, конфиг, init-скрипт — и **нет**
  `/lib/modules`, а `rg351p-gamepad` зависит только от libc;
* в `.config` ядра включены ~35 нужных опций, выключены `CONFIG_MODULES`,
  `DRM`, `SOUND`, `WLAN`, `BT`;
* в `.config` u-boot есть `ROCKCHIP_PX30`/`TARGET_ODROID_GO2`/`SPL_ATF`,
  наш `BOOTCOMMAND` с `sysboot` применился, а `ENV_IS_IN_MMC` отменён;
* **каждая строка обоих фрагментов сверяется с итоговым `.config`** —
  `merge_config.sh` молча выбрасывает несуществующие символы, и это единственный
  способ такое заметить;
* `fdisk -l` показывает GPT, `u-boot-rockchip.bin` непустой, контрольная сумма
  `sdcard.img.gz` сходится.

Артефакт — `rg351p-gamepad-sdcard` (`sdcard.img.gz`, `.sha256`, `.dtb`), хранится 30 дней.

Кэшируются `dl/` и `ccache/` (ключ — хеш defconfig + board + package), поэтому
повторные сборки заметно быстрее. Версию Buildroot можно поменять на лету через
`workflow_dispatch → buildroot_version`.

### 3.2 Локально

```bash
sudo apt-get install -y build-essential git wget cpio unzip rsync bc file \
    patch perl tar libncurses-dev python3 python3-setuptools libssl-dev swig
bash build.sh                 # скачает Buildroot и соберёт образ
bash build.sh menuconfig      # настройки Buildroot
bash build.sh linux-menuconfig
```

Клон Buildroot кладётся в `./work/`, загрузки — в `./dl/`, результат — в `./output/images/`.

### 3.3 Бит исполняемости (важно, если файлы копировали, а не клонировали)

Скрипты должны быть исполняемыми. **Buildroot запускает `post-build.sh` и
`post-image.sh` напрямую** (`Makefile`, цель `target-finalize`:
`$(EXTRA_ENV) $(BR2_ROOTFS_POST_BUILD_SCRIPT) $(TARGET_DIR)`), поэтому без `+x`
сборка падает на самом конце — уже после часа компиляции. Симптом в CI:
`Process completed with exit code 126`.

Проверить и починить в git (режимы хранятся в индексе, `100755` = исполняемый):

```bash
git ls-files -s build.sh tools/*.sh board/anbernic/rg351p/post-*.sh \
                package/rg351p-gamepad/S90rg351p-gamepad
git update-index --chmod=+x build.sh tools/gen-gamepad-desc.sh \
                board/anbernic/rg351p/post-build.sh \
                board/anbernic/rg351p/post-image.sh \
                package/rg351p-gamepad/S90rg351p-gamepad
git commit -m "chmod +x: скрипты должны быть исполняемыми"
```

Workflow на всякий случай делает `chmod +x` сам в обоих заданиях, так что в CI
это больше не воспроизведётся. `S90rg351p-gamepad` и бинарник демона ставятся
через `$(INSTALL) -m 0755`, их режим в git не важен.

---

### 3.4 Скорость сборки

Главный потребитель времени — ядро, а `arm64 defconfig` устроен щедро: в нём
включены **все 42 платформы arm64** (Tegra, Qualcomm, Renesas, i.MX/NXP, Exynos,
Amlogic, MediaTek, Broadcom, Apple, TI K3, Xilinx, STM32, Marvell, Hisilicon…)
вместе с их часами, пинконтроллерами, регуляторами, PHY, термодатчиками и
watchdog'ами, а сверху — `DEBUG_INFO` (DWARF), сети, PCI, SCSI/ATA/NVMe, медиа,
staging, BPF, cgroup, трассировка. Для RK3326 всё это мёртвый код.

Секция «Ускорение сборки» в конце `board/anbernic/rg351p/linux.fragment`
выключает лишнее. Измерено на исходниках 6.12.22
(`make defconfig` → `merge_config.sh` → `olddefconfig`):

| | было | стало |
|---|---|---|
| включённых символов (`=y`/`=m`) в `.config` | 3842 | 1444 |
| платформ `ARCH_*` | 42 | 1 (`ARCH_ROCKCHIP`) |
| `DEBUG_INFO` | DWARF от тулчейна | `DEBUG_INFO_NONE` |
| сети | IPv4+IPv6+netfilter+драйверы NIC/PHY | выключены |

Замерено на одном и том же стенде (исходники 6.12.22, чистое дерево после
`mrproper`, `make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j2 Image`,
2 ядра, gcc 14.2):

| | было | стало | выигрыш |
|---|---|---|---|
| время сборки `Image` | 2045 с (34 мин 05 с) | 561 с (9 мин 21 с) | **3,6×** |
| скомпилировано объектов | 6177 | 2162 | 2,9× |
| размер `Image` | 50,8 МБ | 14,1 МБ | 3,6× |
| включённых символов | 3838 | 1445 | 2,7× |

Побочный, но важный эффект: `Image` в 50,8 МБ впритык подходил к нашей
ext4-партиции в 64 МБ (`BR2_TARGET_ROOTFS_EXT2_SIZE`), где кроме ядра лежат
DTB, busybox и демон. С 14 МБ запас стал комфортным.

Для масштаба: прогон CI со «старой» конфигурацией шёл 48 мин 24 с за **всё**
(тулчейн, rkbin, U-Boot с binman, ядро, rootfs, образ) на 4 vCPU и падал в самом
конце этапа ядра. На четырёх ядрах и с тёплым ccache этап ядра теперь занимает
единицы минут.

Каждая строка фрагмента проверена на «доживает до итогового `.config`» —
иначе `merge_config.sh` молча выбросил бы её, и часть драйверов просто не
собралась бы (так в своё время потерялся `JOYSTICK_ADC`). Локально это делает
`tools/check-linux-fragment.sh /путь/к/исходникам/ядра`, в CI — шаг
«Ранняя проверка: конфигурация ядра» и шаг «Фрагменты конфигурации применились
полностью».

Что ещё ускоряет сборку:

* **ccache** (`BR2_CCACHE=y`, каталог кэшируется между прогонами) — на тёплом
  кэше ядро и U-Boot компилируются в разы быстрее;
* **внешний тулчейн** (`BR2_TOOLCHAIN_EXTERNAL_ARM_AARCH64`) — свой gcc/musl
  не собирается вообще;
* **`CONFIG_MODULES` выключен** — нет ни одного `.ko`, а значит ни `modpost`,
  ни `depmod`, ни установки модулей в rootfs;
* **`dl/` в кэше** — тулчейн, ядро, rkbin и U-Boot не перекачиваются;
* **ранний `linux-configure`** — ошибка в конфигурации стоит минут, а не
  получаса сборки.

Если что-то из выключенного понадобится (например, сеть для отладки через
USB-Ethernet), удалите из фрагмента соответствующую строку — остальное уцелеет.
Обратите внимание: при `# CONFIG_NET is not set` символы `WIRELESS`/`WLAN`/
`BLUETOOTH` становятся невидимыми, поэтому их в фрагменте нет (строка
`# CONFIG_WLAN is not set` просто не дожила бы до `.config`).

## 4. Прошивка и подключение

```bash
gunzip -c output/images/sdcard.img.gz | sudo dd of=/dev/sdX bs=4M status=progress conv=fsync
```

(или balenaEtcher/Rufus — образ обычный, GPT.)

1. Вставьте microSD в RG351P, подключите кабель **USB-A → USB-C в порт OTG**
   (не в порт зарядки — он только принимает питание).
2. Включите устройство. Экран останется чёрным — так и задумано. Признак жизни:
   мигающий светодиод (heartbeat).
3. Через 3–5 секунд на ПК появится «RG351P Gamepad».

**Важно про питание.** В режиме устройства консоль не заряжается от ПК
(мы специально гасим BOOST-регулятор PMIC, чтобы не подавать 5 В навстречу
порту компьютера). Играйте от батареи или используйте Y-кабель/хаб с питанием.

**Выключение:** удерживайте кнопку питания ~6 секунд (аппаратный long-press PMIC).
Программной кнопки питания в мейнлайновом DTS нет.

---

## 5. Устройство прошивки

### 5.1 Device tree

Мейнлайн знает RG351M (`rk3326-anbernic-rg351m.dtsi`, та же плата, что и RG351P),
но в нём **нет органов управления** и **`u2phy_otg` отключён**. Наш
`board/anbernic/rg351p/dts/rockchip/rk3326-anbernic-rg351p.dts` берёт мейнлайновый dtsi
(PMIC rk817, регуляторы, SD, UART — заведомо рабочие) и добавляет:

* **gpio-keys** — 19 кнопок. Раскладка GPIO взята из vendor-DTS Anbernic
  `rk3326-rg351mp-linux.dts` (ядро 4.4, драйвер `odroidgo3-joypad`) и сверена с
  DTS ROCKNIX для клона этой платы (Powkiddy RGB20S/R36S) — совпадает один в один:

  | Кнопка | GPIO | evdev-код | Кнопка | GPIO | evdev-код |
  |---|---|---|---|---|---|
  | D-pad ↑↓←→ | GPIO1_B4..B7 | `BTN_DPAD_*` | Select | GPIO3_B1 | `BTN_SELECT` |
  | A (правая) | GPIO1_A2 | `BTN_EAST` | Start | GPIO3_B4 | `BTN_START` |
  | B (нижняя) | GPIO1_A5 | `BTN_SOUTH` | Fn | GPIO2_A4 | `BTN_MODE` |
  | X (верхняя) | GPIO1_A7 | `BTN_NORTH` | L1 / R1 | GPIO2_A6 / A7 | `BTN_TL` / `BTN_TR` |
  | Y (левая) | GPIO1_A6 | `BTN_WEST` | L2 / R2 | GPIO3_B2 / B7 | `BTN_TL2` / `BTN_TR2` |
  | L3 / R3 | GPIO2_A2 / A3 | `BTN_THUMBL/R` | громкость | GPIO2_A0 / A1 | `KEY_VOLUME*` |

* **Стики.** Оба стика висят на **одном** канале SARADC (канал 1) через аналоговый
  мультиплексор: выбор A=GPIO3_B3, B=GPIO3_B0, разрешение EN=GPIO3_B5 (активный
  низкий). На мейнлайне это выражается связкой `gpio-mux` + `io-channel-mux` +
  `adc-joystick`. Vendor-флаги `invert-absx`/`invert-absy` («required for
  RG351MP») учтены обратным порядком `abs-range = <1023 0>`.

* **USB в режиме устройства:**

  ```dts
  &u2phy   { u2phy_otg: otg-port { status = "okay"; };
             u2phy_host: host-port { status = "disabled"; }; };
  &usb20_otg { dr_mode = "peripheral"; status = "okay"; };
  &usb_midu  { /delete-property/ regulator-always-on; };   /* не питать порт ПК */
  ```

* Дисплей/подсветка отключены (`&dsi`, `&backlight`), светодиод переведён на
  триггер `heartbeat`.

### 5.2 U-Boot

Единственная плата RK3326 в мейнлайновом U-Boot — ODROID-GO Advance
(`odroid-go2_defconfig`), поэтому берём её: его device tree описывает SoC-уровень
(sdmmc, cru, rk817, uart2) и для загрузки Linux годится, а DTB для ядра мы грузим
с диска свой.

* **BL31** — только из rkbin: в мейнлайновом ARM Trusted Firmware платформы
  `rk3326` нет (есть `px30`, но это не замена). Buildroot сам передаёт
  `BL31=.../rk3326_bl31_v1.37.elf` в сборку, binman кладёт его в `u-boot.itb`.
* **TPL/DDR не подменяем**: для PX30/RK3326 в U-Boot есть открытый драйвер DRAM
  (`drivers/ram/rockchip/sdram_px30.c`), поэтому `CONFIG_ROCKCHIP_EXTERNAL_TPL`
  включать не нужно — в отличие от RK3588/RK3568.
* **env отключён** (`CONFIG_ENV_IS_NOWHERE`): штатный `ENV_OFFSET=0x4000` попал бы
  в таблицу разделов GPT, а настраивать нечего — команда загрузки зашита в
  `CONFIG_BOOTCOMMAND`.
* **Загрузка** идёт через `sysboot` (extlinux), а не через `distro_bootcmd`:
  для PX30/RK3326 `arch/arm/mach-rockchip/Kconfig` не делает `imply BOOTSTD_FULL`,
  а `CFG_EXTRA_ENV_SETTINGS` в `include/configs/px30_common.h` не подключает
  `BOOTENV` — переменной `distro_bootcmd` там просто не существует. Поэтому
  фрагмент включает `CONFIG_CMD_SYSBOOT` и `CONFIG_CMD_EXT4`/`CMD_FS_GENERIC`
  (в `odroid-go2_defconfig` их нет, как и `CMD_BOOTD`/`CMD_ELF`), а после двух
  попыток `sysboot` (mmc0 и mmc1) следует явный `load` + `booti`.

### 5.3 Ядро

`arm64 defconfig` + `board/anbernic/rg351p/linux.fragment`:

* `CONFIG_MODULES` выключен — в образе нет ни одного `.ko`, всё вкомпилировано;
* гаджет: `USB_DWC2(_DUAL_ROLE)`, `USB_ROLE_SWITCH`, `USB_GADGET`,
  `USB_LIBCOMPOSITE`, `USB_CONFIGFS`, **`USB_CONFIGFS_F_HID=y`**;
* ввод: `INPUT_EVDEV`, `KEYBOARD_GPIO`, `JOYSTICK_ADC`, `ROCKCHIP_SARADC`,
  `IIO_MUX`, `MUX_GPIO`;
* загрузка: `MMC_DW_ROCKCHIP`, `EXT4_FS`, `EFI_PARTITION`, `DEVTMPFS_MOUNT`,
  `MFD_RK8XX_I2C`, `REGULATOR_RK808`, `PHY_ROCKCHIP_INNO_USB2`, `ROCKCHIP_THERMAL`;
* `INPUT_JOYSTICK=y` — без него `JOYSTICK_ADC` невидим и драйвер аналоговых
  стиков молча не собирается (в arm64 defconfig джойстики выключены);
* `CONFIG_NET` выключен — на плате нет ни Wi-Fi, ни Ethernet, поэтому из rootfs
  убираются `S01syslogd`/`S02klogd`/`S40network` (без `AF_UNIX` они не стартуют);
  логи ядра по-прежнему идут в последовательную консоль `ttyS2`;
* остальное выключено ради скорости сборки — см. раздел 3.4.

### 5.4 Демон `rg351p-gamepad`

Один C-файл, только libc:

1. пробует переключить роль порта через `/sys/class/udc/*/device/usb_role/*/role`
   (если в ядре есть `USB_ROLE_SWITCH`), иначе полагается на `dr_mode` из DTS;
2. монтирует configfs, находит UDC (`ff300000.usb`), собирает гаджет `g1`
   с функцией `hid.usb0` (report descriptor 83 байта, отчёт 7 байт) и привязывает
   его к UDC — появляется `/dev/hidg0`;
3. открывает все `/dev/input/event*`, оставляя те, где есть знакомые кнопки или
   оси (gpio-keys и adc-joystick — это два разных устройства), забирает их
   эксклюзивно через `EVIOCGRAB`;
4. нормализует оси (диапазон из `EVIOCGABS`, при его отсутствии — подбор по
   фактическим значениям; половины масштабируются раздельно, поэтому дрейф нуля
   не перекашивает центр), собирает отчёт и пишет его в `/dev/hidg0`
   (250 Гц опрос, keepalive 8 мс);
5. по `SIGTERM` разбирает гаджет и возвращает роль `host`.

Флаги: `-d` dry-run, `-s` только создать гаджет и выйти, `-v` показывать отчёты,
`-g` не забирать input, `-t MS` keepalive, `-w SEC` ждать появления устройств,
`-D`/`-H`/`-M` — устройство/hidg/конфиг.

Раскладка отчёта (7 байт):

```
байт 0 : кнопки 1..8     байт 1 : кнопки 9..16    байт 2 : hat (0=N..7=NW, 15=нейтраль)
байт 3 : X   байт 4 : Y  (левый стик, 0..255, центр 128)
байт 5 : Z   байт 6 : Rz (правый стик)
```

Идентификация: VID `0x1209` (открытый диапазон pid.codes), PID `0x3510`.

---

## 6. Проверка на ПК

* **Windows:** `joy.cpl` → «RG351P Gamepad», 16 кнопок, 4 оси, hat. В Steam:
  Настройки → Контроллер → «Конфигурация контроллера» → устройство определится
  как Generic Controller (Steam Input).
* **Linux:** `sudo evtest` покажет устройство; `sudo jstest /dev/input/js0` или
  `fftest`. Если геймпад не виден: `lsusb | grep 1209:3510`, `dmesg | tail`.
* **macOS:** виден как обычный джойстик в Steam/SDL-играх.

Если устройство не определяется: проверьте кабель (нужен дата-кабель USB-A ↔
USB-C) и что он воткнут в OTG-порт.

---

## 7. Настройка

`/etc/rg351p-gamepad.conf` (см. комментарии внутри):

```
button BTN_SOUTH     1          # номер кнопки в HID-отчёте 1..16
dpad   BTN_DPAD_UP   up         # up|down|left|right -> hat switch
axis   left_x        ABS_X      # [мин макс центр] [invert]
id_vendor  0x1209
product    "RG351P Gamepad"
```

После правки: `/etc/init.d/S90rg351p-gamepad restart`. Файл лежит в ext4-разделе,
его можно править с ПК (Linux — просто примонтируйте второй раздел образа; или по
UART-консоли).

Чтобы демон **не** стартовал при загрузке, добавьте в bootargs слово `nobridge`.
Быстрый способ без пересборки — поправить `append` в `/boot/extlinux/extlinux.conf`
на SD-карте (его читает команда `sysboot`); «настоящий» способ — то же слово в
`CONFIG_BOOTCOMMAND` в `board/anbernic/rg351p/uboot.fragment`.

---

## 8. Отладка

UART2, 115200 8N1 (на RG351P — тест-поинты, нужен USB-UART 3.3 В). Логин `root`,
пароль пустой.

```sh
/etc/init.d/S90rg351p-gamepad status
cat /sys/class/udc/*                 # должно быть ff300000.usb
ls /sys/kernel/config/usb_gadget/g1  # гаджет
ls -l /dev/hidg0
rg351p-gamepad -v -g                 # смотреть отчёты в реальном времени
rg351p-gamepad -d                    # проверить ввод, не трогая USB
dmesg | grep -iE "dwc2|gadget|hid|adc|joystick|gpio-keys"
tail -f /var/log/rg351p-gamepad.log
```

Если `ls /sys/class/udc/` пусто — ядро не видит контроллер в режиме устройства:
проверьте, что в DTB `dr_mode = "peripheral"` и `otg-port` в `okay`
(`dtc -I dtb -O dts /boot/*.dtb | grep -A4 dr_mode`).

---

## 9. Ограничения и то, что НЕ проверено на живом железе

**Проверено автоматикой** (локально и в CI):

* DTS препроцессируется `cpp` и собирается `dtc` против настоящего дерева ядра
  v6.12.22 — **без единого предупреждения по нашему файлу**; в получившемся DTB
  проверены `dr_mode = "peripheral"`, `otg-port: okay` / `host-port: disabled`,
  `#io-channel-cells` у `io-channel-mux`, отсутствие `regulator-always-on` у
  `usb_midu` и 23 узла `linux,code` (19 кнопок + 4 оси). Именно эта проверка
  поймала две реальные ошибки: несуществующие `mux-gpio`/`muxed-delay-us`
  (правильно `gpio-mux` + `settle-time-us`) и отсутствовавший `#io-channel-cells`
  — без него `of_iio_channel_get()` не разобрал бы ссылку и стики бы не завелись.
* Каждый `CONFIG_*` из `linux.fragment` сверен с Kconfig ядра v6.12
  (`MULTIPLEXER`/`MUX_GPIO`/`IIO_MUX` живут в `drivers/iio/multiplexer/` и
  `drivers/mux/`, а не в `drivers/iio/mux/`; `MFD_RK8XX_I2C`, а не `MFD_RK8XX`).
  В CI дополнительно каждая строка фрагмента сверяется с итоговым `.config`.
* Демон: сборка без предупреждений, E2E «uinput → демон → HID-отчёт», разбор
  конфига и его согласованность с дефолтами в C.
* Внешние версии: архив ядра, тег u-boot, BL31 в закреплённом коммите rkbin.

**Не проверено (нет устройства и нет возможности собрать Buildroot целиком):**

1. **Загрузка.** Цепочка BootROM → idbloader → SPL → BL31(rkbin) → U-Boot →
   ядро собрана по образцу `board/radxa/rock5b` и `configs/engicam_px30_core`,
   но U-Boot использует device tree ODROID-GO Advance, а не RG351P. Плата
   молчит — смотрите UART. Порядок проверки: (а) есть ли вообще вывод SPL
   (если нет — проблема в BL31/DDR, а не в нас); (б) доходит ли U-Boot до
   `Hit any key`; (в) видна ли SD-карта (`mmc dev 0; part list mmc 0`);
   (г) грузится ли ядро (`sysboot mmc 0:1 any ${pxefile_addr_r} /boot/extlinux/extlinux.conf`).
2. **Стики через амукс.** Связка `gpio-mux` + `io-channel-mux` + `adc-joystick`
   воспроизводит vendor-описание (`amux-a/b/en`, 4 канала, SARADC1), но порядок
   каналов (какое состояние мультиплексора — X, а какое — Y) и полярность
   гарантировать нельзя. Проверка на устройстве: `rg351p-gamepad -d -v` и
   пошевелить стиками. Если ось «не та» — поменяйте `axis left_x ABS_RX` и т. п.
   в `/etc/rg351p-gamepad.conf`; если направление наоборот — добавьте `invert`.
   Если `adc-joystick` вообще не поднялся (`dmesg | grep -i mux`), кнопки и
   D-pad продолжат работать — они в отдельном узле `gpio-keys`.
3. **Кнопки.** GPIO сверены по двум независимым источникам, но физическое
   соответствие подписям (A/B/X/Y) стоит проверить `rg351p-gamepad -d -v` и
   при желании перенумеровать в конфиге.
4. **Зарядка.** По OTG-порту консоль не заряжается — это аппаратное следствие
   режима устройства, а не баг.

Известные ограничения RK3326/RG351P: один порт DWC2 → хост **или** устройство,
одновременно нельзя; порт зарядки данные не передаёт; Wi-Fi/BT на плате нет.

---

## 10. Состав каталога

```
external.desc, Config.in, external.mk   BR2_EXTERNAL-обвязка
configs/rg351p_defconfig                вся конфигурация образа
board/anbernic/rg351p/
    dts/rockchip/rk3326-anbernic-rg351p.dts
                                        кнопки, стики, USB-peripheral
                                        (обязательно в подкаталоге вендора:
                                        так требует kbuild ядра >= 6.12)
    linux.fragment                      конфиг ядра
    uboot.fragment                      env/bootcmd/ext4
    genimage.cfg                        разметка SD-карты
    extlinux.conf                       запасной путь загрузки
    post-build.sh, post-image.sh        extlinux в rootfs; сборка sdcard.img
    README-on-device.txt                памятка, кладётся в /root
package/rg351p-gamepad/
    rg351p-gamepad.c                    демон (единственный бинарник образа)
    gamepad_desc.h                      HID report descriptor (83 байта)
    rg351p-gamepad.conf                 маппинг
    S90rg351p-gamepad                   автозапуск
    Config.in, rg351p-gamepad.mk        пакет Buildroot
tools/gen-gamepad-desc.sh               генератор gamepad_desc.h
tools/check-linux-fragment.sh           сверка linux.fragment с .config ядра
                                        (нужны исходники ядра той же версии)
tests/test_conf.py                      проверки конфига и его связи с C-кодом
tests/test_fragment.py                  статические проверки обоих фрагментов
tests/test_c_daemon.py                  E2E на uinput
.github/workflows/build.yml             сборка и проверки в GitHub Actions
build.sh                                локальная сборка
```

Смежные материалы (в соседнем каталоге `../`): `README.md` — общая постановка
задачи и раскладка HID-отчёта, `BUILD.md` — универсальная инструкция для чужих
прошивок, `FIRMWARE.md` — вариант на ROCKNIX, `gamepad_bridge.py` — тот же мост
на Python (используется в ROCKNIX-варианте), `distro/rocknix/` — его упаковка.
