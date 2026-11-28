/*
 * rg351p-gamepad — минимальный демон: кнопки консоли -> USB HID геймпад.
 *
 * Что делает:
 *   1. переключает роль единственного USB-порта RK3326 из host в device
 *      (sysfs usb_role, если ядро собрано с CONFIG_USB_ROLE_SWITCH);
 *   2. создаёт configfs-гаджет с функцией f_hid и привязывает его к UDC;
 *   3. читает встроенные органы управления через evdev, забирая их
 *      эксклюзивно (EVIOCGRAB);
 *   4. пишет 7-байтные HID-отчёты в /dev/hidg0.
 *
 * Зависимости: только libc. Никакого python, libevdev, libusb.
 *
 * Сборка вручную (для проверки на хосте):
 *   gcc -O2 -Wall -Wextra -o rg351p-gamepad rg351p-gamepad.c
 *
 * Опции:
 *   -d            не создавать гаджет, только читать input (dry-run)
 *   -v            печатать каждый отчёт
 *   -g            не забирать input эксклюзивно
 *   -t N          частота опроса/keepalive в мс (по умолчанию 8)
 *   -D PATH       устройство ввода (по умолчанию автопоиск /dev/input/event*)
 *   -H PATH       hidg (по умолчанию /dev/hidg0)
 *   -M PATH       файл маппинга (по умолчанию /etc/rg351p-gamepad.conf)
 *   -s            сразу выйти после создания гаджета (проверка конфигурации)
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <glob.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <linux/input.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "gamepad_desc.h"

#if defined(__GNUC__) && !defined(__clang__)
/* snprintf в PATH_MAX-буферы: gcc не может доказать, что строка влезет */
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

/* ------------------------------------------------------------------------- */
/* Настройки по умолчанию                                                     */
/* ------------------------------------------------------------------------- */

#define GADGET_ROOT      "/sys/kernel/config/usb_gadget"
#define GADGET_NAME      "g1"
#define CONFIGFS_MOUNT   "/sys/kernel/config"
#define HID_FUNC         "hid.usb0"
#define DEFAULT_HIDG     "/dev/hidg0"
#define DEFAULT_CONF     "/etc/rg351p-gamepad.conf"
#define UDC_DIR          "/sys/class/udc"
#define ROLE_SWITCH_GLOB "/sys/class/udc/*/device/usb_role/*/role"

#define DEFAULT_IDVENDOR  "0x1209"   /* pid.codes — открытый диапазон */
#define DEFAULT_IDPRODUCT "0x3510"
#define DEFAULT_MANUF     "RG351P"
#define DEFAULT_PRODUCT   "RG351P Gamepad"

#define MAX_DEVICES      8
#define MAX_BUTTONS      64
#define KEEPALIVE_DEF_MS 8
#define WAIT_DEF_SEC     20
#define POLL_HZ          250

/* Кнопка 1..16 -> бит в отчёте */
#define BTN_IDX(code) ((code) - BTN_JOYSTICK)

/* ------------------------------------------------------------------------- */
/* Логирование                                                                */
/* ------------------------------------------------------------------------- */

#define TEST_BIT(bit, arr) \
	(((arr)[(bit) / (8 * sizeof(long))] >> ((bit) % (8 * sizeof(long)))) & 1UL)

static int opt_verbose;
static int opt_dry_run;
static int opt_no_grab;
static int opt_setup_only;
static int keepalive_ms = KEEPALIVE_DEF_MS;
static int wait_seconds = WAIT_DEF_SEC;
static const char *opt_device;
static const char *opt_hidg = DEFAULT_HIDG;
static const char *opt_conf = DEFAULT_CONF;

static volatile sig_atomic_t want_stop;

static void logmsg(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fputs("[gamepad] ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

static void vlog(const char *fmt, ...)
{
	va_list ap;
	if (!opt_verbose)
		return;
	va_start(ap, fmt);
	fputs("[gamepad] ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

/* ------------------------------------------------------------------------- */
/* Мелкие утилиты                                                             */
/* ------------------------------------------------------------------------- */

static int write_str(const char *path, const char *value)
{
	int fd = open(path, O_WRONLY);
	ssize_t n;

	if (fd < 0)
		return -errno;
	n = write(fd, value, strlen(value));
	close(fd);
	return n < 0 ? -errno : 0;
}

static int write_buf(const char *path, const void *buf, size_t len)
{
	int fd = open(path, O_WRONLY);
	ssize_t n;

	if (fd < 0)
		return -errno;
	n = write(fd, buf, len);
	close(fd);
	return n < 0 ? -errno : 0;
}

static int read_str(const char *path, char *buf, size_t len)
{
	int fd = open(path, O_RDONLY);
	ssize_t n;

	buf[0] = '\0';
	if (fd < 0)
		return -errno;
	n = read(fd, buf, len - 1);
	close(fd);
	if (n < 0)
		return -errno;
	buf[n] = '\0';
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\0'))
		buf[--n] = '\0';
	return 0;
}

static int file_exists(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0;
}

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------------- */
/* Маппинг                                                                    */
/* ------------------------------------------------------------------------- */

/*
 * Формат /etc/rg351p-gamepad.conf — по одной записи в строке:
 *
 *   button <evdev-код> <номер 1..16>
 *   dpad   <evdev-код> up|down|left|right
 *   axis   left_x|left_y|right_x|right_y <evdev-код> [min max center] [invert]
 *   device_name <подстрока>
 *   id_vendor  0x1209
 *   id_product 0x3510
 *   product    "RG351P Gamepad"
 *
 * Пустые строки и строки, начинающиеся с '#', игнорируются.
 * Значения по умолчанию соответствуют RG351P/RG351M (gpio-keys + adc-joystick
 * из rk3326-anbernic-rg351m.dtsi).
 */

enum axis_slot { AXIS_LX, AXIS_LY, AXIS_RX, AXIS_RY, AXIS_MAX };

struct axis_cfg {
	int used;
	__u16 code;
	int have_range;
	int min, max, center;
	int invert;
	/* рантайм */
	int seen_lo, seen_hi;
	int have_center;
	int rt_center;
};

struct map_entry {
	__u16 code;
	int button;          /* 1..16, 0 = не кнопка */
	int dpad;            /* 1=up 2=down 3=left 4=right, 0 = нет */
};

static struct map_entry buttons[MAX_BUTTONS];
static int n_buttons;
static struct axis_cfg axes[AXIS_MAX];
static char device_name[64] = "";	/* пусто = не фильтровать по имени */
static char id_vendor[16] = DEFAULT_IDVENDOR;
static char id_product[16] = DEFAULT_IDPRODUCT;
static char manufacturer[64] = DEFAULT_MANUF;
static char product[64] = DEFAULT_PRODUCT;
static char serial[32] = "0001";

/* D-pad по умолчанию: BTN_DPAD_* (так в мейнлайновом DTS RK3326) */
static const struct { __u16 code; int btn, dpad; } default_map[] = {
	{ BTN_SOUTH,      1,  0 },   /* A      */
	{ BTN_EAST,       2,  0 },   /* B      */
	{ BTN_NORTH,      3,  0 },   /* X      */
	{ BTN_WEST,       4,  0 },   /* Y      */
	{ BTN_TL,         5,  0 },
	{ BTN_TR,         6,  0 },
	{ BTN_TL2,        7,  0 },
	{ BTN_TR2,        8,  0 },
	{ BTN_SELECT,     9,  0 },
	{ BTN_START,     10,  0 },
	{ BTN_THUMBL,    11,  0 },
	{ BTN_THUMBR,    12,  0 },
	{ BTN_MODE,      13,  0 },   /* Fn */
	{ KEY_VOLUMEUP,  14,  0 },
	{ KEY_VOLUMEDOWN,15,  0 },
	{ BTN_DPAD_UP,    0,  1 },
	{ BTN_DPAD_DOWN,  0,  2 },
	{ BTN_DPAD_LEFT,  0,  3 },
	{ BTN_DPAD_RIGHT, 0,  4 },
};

static const struct { __u16 code; int slot; } default_axes[] = {
	{ ABS_X,  AXIS_LX },
	{ ABS_Y,  AXIS_LY },
	{ ABS_RX, AXIS_RX },
	{ ABS_RY, AXIS_RY },
};

static void map_add(__u16 code, int button, int dpad)
{
	int i;

	for (i = 0; i < n_buttons; i++) {
		if (buttons[i].code == code) {
			if (button)
				buttons[i].button = button;
			if (dpad)
				buttons[i].dpad = dpad;
			return;
		}
	}
	if (n_buttons >= MAX_BUTTONS)
		return;
	buttons[n_buttons].code = code;
	buttons[n_buttons].button = button;
	buttons[n_buttons].dpad = dpad;
	n_buttons++;
}

static const struct map_entry *map_find(__u16 code)
{
	int i;

	for (i = 0; i < n_buttons; i++)
		if (buttons[i].code == code)
			return &buttons[i];
	return NULL;
}

static int axis_slot_by_code(__u16 code)
{
	int i;

	for (i = 0; i < AXIS_MAX; i++)
		if (axes[i].used && axes[i].code == code)
			return i;
	return -1;
}

static void map_defaults(void)
{
	size_t i;
	int s;

	for (i = 0; i < sizeof(default_map) / sizeof(default_map[0]); i++)
		map_add(default_map[i].code, default_map[i].btn,
			default_map[i].dpad);

	for (i = 0; i < sizeof(default_axes) / sizeof(default_axes[0]); i++) {
		s = default_axes[i].slot;
		axes[s].used = 1;
		axes[s].code = default_axes[i].code;
	}
}

static int parse_int(const char *s, int *out)
{
	char *end;
	long v;

	errno = 0;
	v = strtol(s, &end, 0);
	if (errno || end == s)
		return -1;
	*out = (int)v;
	return 0;
}

static int slot_from_name(const char *name)
{
	if (!strcmp(name, "left_x"))  return AXIS_LX;
	if (!strcmp(name, "left_y"))  return AXIS_LY;
	if (!strcmp(name, "right_x")) return AXIS_RX;
	if (!strcmp(name, "right_y")) return AXIS_RY;
	return -1;
}

/* Разбирает "123", "0x130" или имя "BTN_SOUTH" из input-event-codes */
static int parse_code(const char *s, __u16 *out)
{
	static const struct { const char *n; __u16 c; } names[] = {
		{ "BTN_SOUTH", BTN_SOUTH }, { "BTN_A", BTN_SOUTH },
		{ "BTN_EAST", BTN_EAST },   { "BTN_B", BTN_EAST },
		{ "BTN_NORTH", BTN_NORTH }, { "BTN_X", BTN_NORTH },
		{ "BTN_WEST", BTN_WEST },   { "BTN_Y", BTN_WEST },
		{ "BTN_TL", BTN_TL }, { "BTN_TR", BTN_TR },
		{ "BTN_TL2", BTN_TL2 }, { "BTN_TR2", BTN_TR2 },
		{ "BTN_SELECT", BTN_SELECT }, { "BTN_START", BTN_START },
		{ "BTN_MODE", BTN_MODE },
		{ "BTN_THUMBL", BTN_THUMBL }, { "BTN_THUMBR", BTN_THUMBR },
		{ "BTN_DPAD_UP", BTN_DPAD_UP }, { "BTN_DPAD_DOWN", BTN_DPAD_DOWN },
		{ "BTN_DPAD_LEFT", BTN_DPAD_LEFT }, { "BTN_DPAD_RIGHT", BTN_DPAD_RIGHT },
		{ "KEY_F1", KEY_F1 }, { "KEY_F2", KEY_F2 },
		{ "KEY_F3", KEY_F3 }, { "KEY_F4", KEY_F4 }, { "KEY_F5", KEY_F5 },
		{ "KEY_VOLUMEUP", KEY_VOLUMEUP }, { "KEY_VOLUMEDOWN", KEY_VOLUMEDOWN },
		{ "KEY_POWER", KEY_POWER },
		{ "ABS_X", ABS_X }, { "ABS_Y", ABS_Y }, { "ABS_Z", ABS_Z },
		{ "ABS_RX", ABS_RX }, { "ABS_RY", ABS_RY }, { "ABS_RZ", ABS_RZ },
		{ "ABS_HAT0X", ABS_HAT0X }, { "ABS_HAT0Y", ABS_HAT0Y },
	};
	size_t i;
	int v;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (!strcasecmp(s, names[i].n)) {
			*out = names[i].c;
			return 0;
		}
	}
	if (parse_int(s, &v) == 0 && v >= 0 && v <= 0xffff) {
		*out = (__u16)v;
		return 0;
	}
	return -1;
}

static void strip_quotes(char *s)
{
	size_t n = strlen(s);

	if (n >= 2 && s[0] == '"' && s[n - 1] == '"') {
		memmove(s, s + 1, n - 2);
		s[n - 2] = '\0';
	}
}

static void map_load(const char *path)
{
	char line[256];
	FILE *f;
	int lineno = 0;

	if (!file_exists(path)) {
		vlog("конфиг %s не найден — работаем с дефолтами", path);
		return;
	}
	f = fopen(path, "r");
	if (!f) {
		logmsg("не открыть %s: %s", path, strerror(errno));
		return;
	}
	while (fgets(line, sizeof(line), f)) {
		char *p = line, *tok[8];
		int nt = 0, v;
		__u16 code;

		lineno++;
		while (*p && isspace((unsigned char)*p))
			p++;
		if (!*p || *p == '#')
			continue;
		p[strcspn(p, "\r\n")] = '\0';

		for (char *save = NULL, *t = strtok_r(p, " \t", &save);
		     t && nt < 8; t = strtok_r(NULL, " \t", &save))
			tok[nt++] = t;
		if (!nt)
			continue;

		if (!strcmp(tok[0], "device_name") && nt >= 2) {
			snprintf(device_name, sizeof(device_name), "%s", tok[1]);
		} else if (!strcmp(tok[0], "id_vendor") && nt >= 2) {
			snprintf(id_vendor, sizeof(id_vendor), "%s", tok[1]);
		} else if (!strcmp(tok[0], "id_product") && nt >= 2) {
			snprintf(id_product, sizeof(id_product), "%s", tok[1]);
		} else if (!strcmp(tok[0], "manufacturer") && nt >= 2) {
			strip_quotes(tok[1]);
			snprintf(manufacturer, sizeof(manufacturer), "%s", tok[1]);
		} else if (!strcmp(tok[0], "product") && nt >= 2) {
			strip_quotes(tok[1]);
			snprintf(product, sizeof(product), "%s", tok[1]);
		} else if (!strcmp(tok[0], "button") && nt >= 3) {
			if (parse_code(tok[1], &code) || parse_int(tok[2], &v) ||
			    v < 1 || v > 16) {
				logmsg("%s:%d: неверная строка button", path, lineno);
				continue;
			}
			map_add(code, v, 0);
		} else if (!strcmp(tok[0], "dpad") && nt >= 3) {
			int dir = 0;

			if (!strcmp(tok[2], "up")) dir = 1;
			else if (!strcmp(tok[2], "down")) dir = 2;
			else if (!strcmp(tok[2], "left")) dir = 3;
			else if (!strcmp(tok[2], "right")) dir = 4;
			if (!dir || parse_code(tok[1], &code)) {
				logmsg("%s:%d: неверная строка dpad", path, lineno);
				continue;
			}
			map_add(code, 0, dir);
		} else if (!strcmp(tok[0], "axis") && nt >= 3) {
			int slot = slot_from_name(tok[1]);

			if (slot < 0 || parse_code(tok[2], &code)) {
				logmsg("%s:%d: неверная строка axis", path, lineno);
				continue;
			}
			axes[slot].used = 1;
			axes[slot].code = code;
			if (nt >= 6 && !parse_int(tok[3], &axes[slot].min) &&
			    !parse_int(tok[4], &axes[slot].max) &&
			    !parse_int(tok[5], &axes[slot].center)) {
				axes[slot].have_range = 1;
			}
			if (nt >= 7 && !strcmp(tok[6], "invert"))
				axes[slot].invert = 1;
		} else {
			logmsg("%s:%d: неизвестная директива '%s'", path, lineno, tok[0]);
		}
	}
	fclose(f);
	logmsg("конфиг %s прочитан", path);
}

/* ------------------------------------------------------------------------- */
/* Состояние геймпада                                                         */
/* ------------------------------------------------------------------------- */

struct pad_state {
	uint16_t buttons;
	unsigned char hat_up, hat_down, hat_left, hat_right;
	unsigned char axis[AXIS_MAX];
	uint8_t report[GAMEPAD_REPORT_LEN];
};

static unsigned char hat_value(const struct pad_state *s)
{
	if (s->hat_up && s->hat_right) return 1;
	if (s->hat_down && s->hat_right) return 3;
	if (s->hat_down && s->hat_left) return 5;
	if (s->hat_up && s->hat_left) return 7;
	if (s->hat_up) return 0;
	if (s->hat_right) return 2;
	if (s->hat_down) return 4;
	if (s->hat_left) return 6;
	return 15;
}

static int pack_report(struct pad_state *s)
{
	uint8_t out[GAMEPAD_REPORT_LEN];

	out[0] = s->buttons & 0xff;
	out[1] = (s->buttons >> 8) & 0xff;
	out[2] = hat_value(s) & 0x0f;
	out[3] = s->axis[AXIS_LX];
	out[4] = s->axis[AXIS_LY];
	out[5] = s->axis[AXIS_RX];
	out[6] = s->axis[AXIS_RY];

	if (memcmp(out, s->report, sizeof(out)) == 0)
		return 0;
	memcpy(s->report, out, sizeof(out));
	return 1;
}

/* ------------------------------------------------------------------------- */
/* Нормализация осей                                                          */
/* ------------------------------------------------------------------------- */

static int clamp8(int v)
{
	return v < 0 ? 0 : (v > 255 ? 255 : v);
}

/*
 * Половинки масштабируются раздельно, поэтому дрейф нуля не даёт перекоса:
 *   center -> 128, min -> 1, max -> 255.
 * Если диапазон не задан в конфиге — берём его из EVIOCGABS, а при отсутствии
 * и там наблюдаем за реальными значениями.
 */
static unsigned char axis_normalize(struct axis_cfg *a, int raw)
{
	int lo, hi, center, span_hi, span_lo, v;

	if (a->have_range) {
		lo = a->min;
		hi = a->max;
		center = a->center;
	} else {
		if (a->seen_lo == 0 && a->seen_hi == 0) {
			a->seen_lo = a->seen_hi = raw;
		} else {
			if (raw < a->seen_lo) a->seen_lo = raw;
			if (raw > a->seen_hi) a->seen_hi = raw;
		}
		lo = a->seen_lo;
		hi = a->seen_hi;
		center = a->have_center ? a->rt_center : (lo + hi) / 2;
		a->rt_center = center;
		a->have_center = 1;
		if (hi <= lo)
			return 128;
	}

	if (a->invert)
		raw = 2 * center - raw;

	span_hi = hi - center;
	span_lo = center - lo;
	if (span_hi < 1) span_hi = 1;
	if (span_lo < 1) span_lo = 1;

	if (raw >= center)
		v = 128 + (raw - center) * 127 / span_hi;
	else
		v = 128 - (center - raw) * 127 / span_lo;

	return (unsigned char)clamp8(v);
}

/* ------------------------------------------------------------------------- */
/* Роль USB-порта и гаджет                                                    */
/* ------------------------------------------------------------------------- */

static char udc_name[64];

static int find_udc(void)
{
	DIR *d = opendir(UDC_DIR);
	struct dirent *e;

	if (!d)
		return -1;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.')
			continue;
		snprintf(udc_name, sizeof(udc_name), "%s", e->d_name);
		closedir(d);
		return 0;
	}
	closedir(d);
	return -1;
}

static int set_usb_role(const char *role)
{
	glob_t g;
	size_t i;
	int changed = 0;

	if (glob(ROLE_SWITCH_GLOB, 0, NULL, &g) != 0 || g.gl_pathc == 0) {
		globfree(&g);
		return -1;
	}
	for (i = 0; i < g.gl_pathc; i++) {
		char cur[16];

		if (read_str(g.gl_pathv[i], cur, sizeof(cur)) == 0 &&
		    strcmp(cur, role) == 0)
			continue;
		if (write_str(g.gl_pathv[i], role) == 0) {
			logmsg("роль USB: %s -> %s (%s)", cur, role, g.gl_pathv[i]);
			changed = 1;
		} else {
			logmsg("не записать %s: %s", g.gl_pathv[i], strerror(errno));
		}
	}
	globfree(&g);
	return changed ? 0 : -1;
}

static int gadget_path(char *buf, size_t len, const char *fmt, ...)
{
	va_list ap;
	int n;

	n = snprintf(buf, len, "%s/%s/", GADGET_ROOT, GADGET_NAME);
	if (n < 0 || (size_t)n >= len)
		return -1;
	va_start(ap, fmt);
	vsnprintf(buf + n, len - n, fmt, ap);
	va_end(ap);
	return 0;
}

static int ensure_dir(const char *path)
{
	if (mkdir(path, 0755) == 0 || errno == EEXIST)
		return 0;
	return -errno;
}

static int mount_configfs(void)
{
	struct stat st;

	if (stat(CONFIGFS_MOUNT, &st) == 0) {
		/* уже может быть примонтирован — проверяем наличие usb_gadget */
		if (file_exists(GADGET_ROOT))
			return 0;
	}
	if (mount("configfs", CONFIGFS_MOUNT, "configfs", 0, NULL) == 0)
		return 0;
	if (errno == EBUSY)
		return 0;
	return file_exists(GADGET_ROOT) ? 0 : -errno;
}

static int create_gadget(void)
{
	char p[PATH_MAX];
	int rc;

	if (mount_configfs() != 0) {
		logmsg("configfs недоступен (нужен CONFIG_USB_CONFIGFS)");
		return -1;
	}
	if (find_udc() != 0) {
		logmsg("в %s пусто: ядро не видит UDC. Нужны dr_mode=peripheral "
		       "(или usb-role-switch) и CONFIG_USB_DWC2", UDC_DIR);
		return -1;
	}
	logmsg("UDC: %s", udc_name);

	gadget_path(p, sizeof(p), "");
	if (ensure_dir(p) != 0) {
		logmsg("не создать %s: %s", p, strerror(errno));
		return -1;
	}
	gadget_path(p, sizeof(p), "strings/0x409");
	ensure_dir(p);
	gadget_path(p, sizeof(p), "configs/c.1/strings/0x409");
	ensure_dir(p);
	gadget_path(p, sizeof(p), "functions/" HID_FUNC);
	if (ensure_dir(p) != 0) {
		logmsg("не создать функцию %s: в ядре нет CONFIG_USB_CONFIGFS_F_HID", p);
		return -1;
	}

	gadget_path(p, sizeof(p), "idVendor");
	write_str(p, id_vendor);
	gadget_path(p, sizeof(p), "idProduct");
	write_str(p, id_product);
	gadget_path(p, sizeof(p), "bcdUSB");
	write_str(p, "0x0200");
	gadget_path(p, sizeof(p), "bcdDevice");
	write_str(p, "0x0100");

	gadget_path(p, sizeof(p), "strings/0x409/manufacturer");
	write_str(p, manufacturer);
	gadget_path(p, sizeof(p), "strings/0x409/product");
	write_str(p, product);
	gadget_path(p, sizeof(p), "strings/0x409/serialnumber");
	write_str(p, serial);

	gadget_path(p, sizeof(p), "configs/c.1/strings/0x409/configuration");
	write_str(p, "HID Gamepad");
	gadget_path(p, sizeof(p), "configs/c.1/bmAttributes");
	write_str(p, "0xC0");
	gadget_path(p, sizeof(p), "configs/c.1/MaxPower");
	write_str(p, "250");

	gadget_path(p, sizeof(p), "functions/" HID_FUNC "/report_desc");
	rc = write_buf(p, gamepad_report_desc, sizeof(gamepad_report_desc));
	if (rc != 0) {
		logmsg("не записать report_desc: %s", strerror(-rc));
		return -1;
	}
	gadget_path(p, sizeof(p), "functions/" HID_FUNC "/report_length");
	{
		char v[8];
		snprintf(v, sizeof(v), "%d", GAMEPAD_REPORT_LEN);
		write_str(p, v);
	}
	gadget_path(p, sizeof(p), "functions/" HID_FUNC "/subclass");
	write_str(p, "0");
	gadget_path(p, sizeof(p), "functions/" HID_FUNC "/protocol");
	write_str(p, "0");

	gadget_path(p, sizeof(p), "configs/c.1/" HID_FUNC);
	if (!file_exists(p)) {
		char target[PATH_MAX];

		gadget_path(target, sizeof(target), "functions/" HID_FUNC);
		if (symlink(target, p) != 0 && errno != EEXIST) {
			logmsg("не связать функцию с конфигом: %s", strerror(errno));
			return -1;
		}
	}

	gadget_path(p, sizeof(p), "UDC");
	rc = write_str(p, udc_name);
	if (rc != 0) {
		logmsg("не привязать к UDC: %s", strerror(-rc));
		return -1;
	}

	/* /dev/hidg0 создаёт udev/mdev; даём ему мгновение */
	for (int i = 0; i < 40 && !file_exists(opt_hidg); i++)
		usleep(50000);
	if (!file_exists(opt_hidg)) {
		logmsg("%s не появился", opt_hidg);
		return -1;
	}
	logmsg("гаджет поднят: %s, отчёт %d байт", opt_hidg, GAMEPAD_REPORT_LEN);
	return 0;
}

static void destroy_gadget(void)
{
	char p[PATH_MAX];
	DIR *d;
	struct dirent *e;

	gadget_path(p, sizeof(p), "");
	if (!file_exists(p))
		return;

	gadget_path(p, sizeof(p), "UDC");
	write_str(p, "");

	gadget_path(p, sizeof(p), "configs/c.1");
	if ((d = opendir(p)) != NULL) {
		while ((e = readdir(d)) != NULL) {
			char link[PATH_MAX];

			if (e->d_name[0] == '.')
				continue;
			snprintf(link, sizeof(link), "%s/%s", p, e->d_name);
			unlink(link);
		}
		closedir(d);
	}
	gadget_path(p, sizeof(p), "functions/" HID_FUNC);
	rmdir(p);
	gadget_path(p, sizeof(p), "configs/c.1/strings/0x409");
	rmdir(p);
	gadget_path(p, sizeof(p), "configs/c.1");
	rmdir(p);
	gadget_path(p, sizeof(p), "strings/0x409");
	rmdir(p);
	gadget_path(p, sizeof(p), "");
	rmdir(p);
	logmsg("гаджет разобран");
}

/* ------------------------------------------------------------------------- */
/* Устройства ввода                                                           */
/* ------------------------------------------------------------------------- */

struct input_dev {
	int fd;
	char path[64];
	char name[128];
	int grabbed;
};

static struct input_dev devices[MAX_DEVICES];
static int n_devices;

static void dev_grab(struct input_dev *d, int on)
{
	if (ioctl(d->fd, EVIOCGRAB, on ? 1 : 0) == 0)
		d->grabbed = on;
	else
		logmsg("EVIOCGRAB(%s) не сработал: %s", d->path, strerror(errno));
}

/* Возвращает 1, если устройство похоже на наш геймпад */
static int dev_open(const char *path)
{
	struct input_dev *d = &devices[n_devices];
	unsigned long keybits[(KEY_MAX + 7) / (8 * sizeof(long)) + 1] = { 0 };
	unsigned long absbits[(ABS_CNT + 7) / (8 * sizeof(long)) + 1] = { 0 };
	int i, has_key = 0, has_axis = 0;

	memset(d, 0, sizeof(*d));
	d->fd = open(path, O_RDONLY | O_NONBLOCK);
	if (d->fd < 0)
		return 0;
	snprintf(d->path, sizeof(d->path), "%s", path);

	if (ioctl(d->fd, EVIOCGNAME(sizeof(d->name)), d->name) < 0)
		d->name[0] = '\0';
	if (device_name[0] && !strstr(d->name, device_name))
		goto skip;
	if (ioctl(d->fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) < 0)
		goto skip;
	if (ioctl(d->fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits) < 0)
		goto skip;

	for (i = 0; i < n_buttons; i++) {
		unsigned int c = buttons[i].code;

		if (c <= KEY_MAX && TEST_BIT(c, keybits)) {
			has_key = 1;
			break;
		}
	}
	/* Кнопки и стики — это РАЗНЫЕ input-устройства (gpio-keys и
	 * adc-joystick), поэтому годится и устройство только с осями. */
	for (i = 0; i < AXIS_MAX; i++) {
		if (axes[i].used && TEST_BIT(axes[i].code, absbits)) {
			has_axis = 1;
			break;
		}
	}
	if (!has_key && !has_axis)
		goto skip;

	/* Диапазоны осей берём из EVIOCGABS — но только для тех осей, которые
	 * устройство реально заявляет: для незаявленных EVIOCGABS возвращает
	 * мусор, а не ошибку. */
	for (i = 0; i < AXIS_MAX; i++) {
		struct input_absinfo ai;

		if (!axes[i].used || !TEST_BIT(axes[i].code, absbits))
			continue;
		if (axes[i].have_range)
			continue;
		if (ioctl(d->fd, EVIOCGABS(axes[i].code), &ai) == 0 &&
		    ai.maximum > ai.minimum) {
			axes[i].seen_lo = ai.minimum;
			axes[i].seen_hi = ai.maximum;
			vlog("ось %d: диапазон из ядра %d..%d", i,
			     ai.minimum, ai.maximum);
		}
	}

	if (!opt_no_grab && !opt_dry_run)
		dev_grab(d, 1);

	logmsg("+ %-20s %s", d->path, d->name);
	n_devices++;
	return 1;

skip:
	close(d->fd);
	return 0;
}

static void dev_scan(void)
{
	glob_t g;
	size_t i;

	if (opt_device) {
		if (!dev_open(opt_device))
			logmsg("не открыть %s: %s", opt_device, strerror(errno));
		return;
	}
	if (glob("/dev/input/event*", 0, NULL, &g) != 0) {
		logmsg("в /dev/input нет устройств");
		return;
	}
	for (i = 0; i < g.gl_pathc && n_devices < MAX_DEVICES; i++)
		dev_open(g.gl_pathv[i]);
	globfree(&g);
}

/* Устройство исчезло (например, выдернули): выкидываем его из массива. */
static void dev_drop(int idx)
{
	int i;

	if (idx < 0 || idx >= n_devices)
		return;
	logmsg("- %s (%s) отвалилось", devices[idx].path, devices[idx].name);
	if (devices[idx].grabbed)
		dev_grab(&devices[idx], 0);
	close(devices[idx].fd);
	for (i = idx; i < n_devices - 1; i++)
		devices[i] = devices[i + 1];
	n_devices--;
}

static void dev_close_all(void)
{
	int i;

	for (i = 0; i < n_devices; i++) {
		if (devices[i].grabbed)
			dev_grab(&devices[i], 0);
		close(devices[i].fd);
	}
	n_devices = 0;
}

/* ------------------------------------------------------------------------- */
/* Обработка событий                                                          */
/* ------------------------------------------------------------------------- */

static void apply_event(struct pad_state *s, const struct input_event *ev)
{
	const struct map_entry *m;
	int slot;

	if (ev->type == EV_KEY) {
		m = map_find(ev->code);
		if (!m)
			return;
		if (m->button) {
			uint16_t bit = 1u << (m->button - 1);

			if (ev->value)
				s->buttons |= bit;
			else
				s->buttons &= ~bit;
		} else if (m->dpad) {
			unsigned char *flag = m->dpad == 1 ? &s->hat_up :
					      m->dpad == 2 ? &s->hat_down :
					      m->dpad == 3 ? &s->hat_left :
							     &s->hat_right;
			*flag = ev->value ? 1 : 0;
		}
		return;
	}

	if (ev->type == EV_ABS) {
		slot = axis_slot_by_code(ev->code);
		if (slot >= 0)
			s->axis[slot] = axis_normalize(&axes[slot], ev->value);
		else if (ev->code == ABS_HAT0Y) {
			s->hat_up = ev->value < 0;
			s->hat_down = ev->value > 0;
		} else if (ev->code == ABS_HAT0X) {
			s->hat_left = ev->value < 0;
			s->hat_right = ev->value > 0;
		}
	}
}

/* ------------------------------------------------------------------------- */
/* Главный цикл                                                               */
/* ------------------------------------------------------------------------- */

static void on_signal(int sig)
{
	(void)sig;
	want_stop = 1;
}

static void usage(FILE *out, const char *argv0)
{
	fprintf(out,
		"Использование: %s [опции]\n"
		"  -d            dry-run: не создавать гаджет, не писать в hidg\n"
		"  -s            только создать гаджет и выйти (проверка)\n"
		"  -v            подробный лог\n"
		"  -g            не забирать input эксклюзивно\n"
		"  -t MS         период keepalive в мс (по умолчанию %d)\n"
		"  -w SEC        сколько ждать появления /dev/input/event* (по умолч. %d)\n"
		"  -D PATH       устройство ввода (иначе автопоиск)\n"
		"  -H PATH       hidg (по умолчанию %s)\n"
		"  -M PATH       конфиг (по умолчанию %s)\n",
		argv0, KEEPALIVE_DEF_MS, WAIT_DEF_SEC, DEFAULT_HIDG, DEFAULT_CONF);
}

int main(int argc, char **argv)
{
	struct pad_state state;
	struct pollfd pfds[MAX_DEVICES];
	int hid_fd = -1, i, opt, role_switched = 0;
	long long last_send = 0, last_rescan = 0;

	memset(&state, 0, sizeof(state));
	for (i = 0; i < AXIS_MAX; i++)
		state.axis[i] = 128;

	while ((opt = getopt(argc, argv, "dvgt:w:D:H:M:sh")) != -1) {
		switch (opt) {
		case 'd': opt_dry_run = 1; break;
		case 'v': opt_verbose = 1; break;
		case 'g': opt_no_grab = 1; break;
		case 's': opt_setup_only = 1; break;
		case 't': keepalive_ms = atoi(optarg); break;
		case 'w': wait_seconds = atoi(optarg); break;
		case 'D': opt_device = optarg; break;
		case 'H': opt_hidg = optarg; break;
		case 'M': opt_conf = optarg; break;
		case 'h': usage(stdout, argv[0]); return 0;
		default:  usage(stderr, argv[0]); return 2;
		}
	}
	if (keepalive_ms < 1)
		keepalive_ms = 1;

	map_defaults();
	map_load(opt_conf);

	if (!opt_dry_run) {
		if (geteuid() != 0) {
			logmsg("нужен root (или -d для dry-run)");
			return 1;
		}
		/* 1. роль порта: device. Если usb_role нет — надеемся на
		 *    dr_mode=peripheral в DTB. */
		if (set_usb_role("device") == 0)
			role_switched = 1;
		else
			vlog("sysfs usb_role не найден — полагаюсь на DTB");

		/* 2. гаджет */
		if (create_gadget() != 0) {
			if (role_switched)
				set_usb_role("host");
			return 1;
		}
		if (opt_setup_only)
			return 0;

		hid_fd = open(opt_hidg, O_WRONLY);
		if (hid_fd < 0) {
			logmsg("не открыть %s: %s", opt_hidg, strerror(errno));
			destroy_gadget();
			if (role_switched)
				set_usb_role("host");
			return 1;
		}
	}

	/* gpio-keys появляется сразу, а adc-joystick может заявиться позже
	 * (ждёт IIO-каналы), поэтому ждём и пересканируем. */
	dev_scan();
	for (i = 0; n_devices == 0 && i < wait_seconds; i++) {
		if (i == 0)
			logmsg("жду появления устройств ввода (%d с)...",
			       wait_seconds);
		sleep(1);
		dev_scan();
	}
	if (n_devices == 0) {
		logmsg("не найдено ни одного подходящего устройства ввода "
		       "(проверьте DTS: gpio-keys / adc-joystick)");
		if (hid_fd >= 0) {
			destroy_gadget();
			if (role_switched)
				set_usb_role("host");
		}
		return 1;
	}

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGPIPE, SIG_IGN);

	logmsg("мост запущен (отчёт %d байт, keepalive %d мс)",
	       GAMEPAD_REPORT_LEN, keepalive_ms);

	while (!want_stop) {
		long long now = now_ms();
		int timeout = (int)(1000 / POLL_HZ);
		int n;

		for (i = 0; i < n_devices; i++) {
			pfds[i].fd = devices[i].fd;
			pfds[i].events = POLLIN;
			pfds[i].revents = 0;
		}
		n = poll(pfds, n_devices, timeout);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			logmsg("poll: %s", strerror(errno));
			break;
		}

		for (i = 0; i < n_devices && n > 0; i++) {
			if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
				dev_drop(i);
				i--;
				n--;
				continue;
			}
			if (!(pfds[i].revents & POLLIN))
				continue;
			for (;;) {
				struct input_event ev[32];
				ssize_t rd = read(devices[i].fd, ev, sizeof(ev));
				size_t k;

				if (rd < 0) {
					if (errno == EAGAIN || errno == EWOULDBLOCK)
						break;
					logmsg("read %s: %s", devices[i].path,
					       strerror(errno));
					break;
				}
				if (rd == 0)
					break;
				for (k = 0; k + sizeof(ev[0]) <= (size_t)rd; k += sizeof(ev[0]))
					apply_event(&state, &ev[k / sizeof(ev[0])]);
			}
		}

		/* Если все устройства пропали — пробуем найти их снова. */
		if (n_devices == 0 && now - last_rescan > 1000) {
			last_rescan = now;
			dev_scan();
		}

		now = now_ms();
		if (pack_report(&state) || now - last_send >= keepalive_ms) {
			last_send = now;
			if (opt_verbose)
				fprintf(stderr, "\r  btn=%04x hat=%2d axes=%3d %3d %3d %3d   ",
					state.buttons, hat_value(&state),
					state.axis[0], state.axis[1],
					state.axis[2], state.axis[3]);
			if (hid_fd >= 0) {
				ssize_t w = write(hid_fd, state.report,
						  sizeof(state.report));
				if (w < 0 && errno != ENODEV && errno != ESHUTDOWN)
					vlog("write hidg: %s", strerror(errno));
			}
		}
	}

	if (opt_verbose)
		fputc('\n', stderr);
	logmsg("останавливаюсь");
	dev_close_all();
	if (hid_fd >= 0)
		close(hid_fd);
	if (!opt_dry_run) {
		destroy_gadget();
		if (role_switched)
			set_usb_role("host");
	}
	return 0;
}
