/* Verifies that a Uxn ROM works as a plumb target: SolarOS launches the
 * runner as `uxn <rom> <deep-link args..>` for an installed
 * sys/app/<slug>/<slug>.rom, and the runner forwards everything after
 * the ROM path through the stock Console ARG/EOA/END framing, so the
 * ROM consumes its deep link like on any Varvara host. The embedded
 * echo ROM prints each Console byte it reads and exits on the END
 * marker; the same bytes serve as the core-test console oracle. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define main uxn_entry
#include "../src/main.c"
#undef main

/* Echo ROM from uxn_core_test.c: prints "S", echoes every Console read
 * byte until the END type, prints "E\n", runs the arithmetic probe and
 * exits through System/state 3. */
static const Uint8 console_rom[] = {
	0xa0, 0x01, 0x93, 0x60, 0x00, 0x82, 0xa0, 0x01, 0x0d, 0x80, 0x10, 0x37,
	0x00, 0x80, 0x17, 0x16, 0x80, 0x04, 0x08, 0x20, 0x00, 0x07, 0x80, 0x12,
	0x16, 0x80, 0x18, 0x17, 0x00, 0xa0, 0x01, 0x95, 0x60, 0x00, 0x65, 0x80,
	0x41, 0x80, 0x42, 0x18, 0x80, 0x18, 0x17, 0x80, 0x42, 0x80, 0x41, 0x19,
	0x80, 0x18, 0x17, 0x80, 0x0c, 0x80, 0x0d, 0x1a, 0x80, 0x18, 0x17, 0x80,
	0x9c, 0x80, 0x0d, 0x1b, 0x80, 0x18, 0x17, 0x80, 0x0f, 0x80, 0xf0, 0x1c,
	0x80, 0x18, 0x17, 0x80, 0x0f, 0x80, 0xf0, 0x1d, 0x80, 0x18, 0x17, 0x80,
	0x0f, 0x80, 0xf0, 0x1e, 0x80, 0x18, 0x17, 0x80, 0x34, 0x80, 0x12, 0x1f,
	0x80, 0x18, 0x17, 0x80, 0x12, 0x80, 0x34, 0x80, 0x56, 0x05, 0x80, 0x18,
	0x17, 0x80, 0x7f, 0x80, 0x01, 0x01, 0x80, 0x18, 0x17, 0x80, 0x12, 0x80,
	0x34, 0x06, 0x18, 0x80, 0x18, 0x17, 0x02, 0x02, 0x02, 0x02, 0x80, 0x03,
	0x80, 0x0f, 0x17, 0x00, 0x94, 0x80, 0x18, 0x17, 0x21, 0x94, 0x20, 0xff,
	0xf7, 0x22, 0x6c, 0x53, 0x00, 0x45, 0x0a};

/* The arithmetic probe the ROM prints after "E\n". */
#define CONSOLE_PROBE "\x83\x01\x9c\x0c\x00\xff\xff\x1a\x12\x02\x68"

static Uint8 reported[512];
static size_t report_length;
static int exit_code = -1;
static const char *current_directory = "/app/target";

static void reset_report(void)
{
	report_length = 0;
	exit_code = -1;
}

static int capture_write_utf8(const char *text, size_t len)
{
	assert(report_length + len <= sizeof(reported));
	memcpy(reported + report_length, text, len);
	report_length += len;
	return (int)len;
}

static int normalize_stub(const char *path, char *out, size_t capacity)
{
	int written = snprintf(out, capacity, "%s", path);
	return written >= 0 && (size_t)written < capacity
		? SOLAR_OS_NATIVE_OK : SOLAR_OS_NATIVE_ERROR_INVALID_SIZE;
}

static int resolve_stub(const char *cwd, const char *path, char *out, size_t capacity)
{
	if(path[0] == '/') return normalize_stub(path, out, capacity);
	int written = snprintf(out, capacity, "%s%s%s", cwd,
		!strcmp(cwd, "/") ? "" : "/", path);
	return written >= 0 && (size_t)written < capacity
		? SOLAR_OS_NATIVE_OK : SOLAR_OS_NATIVE_ERROR_INVALID_SIZE;
}

static int mount_point_stub(const char *path, char *out, size_t capacity)
{
	(void)path;
	return normalize_stub("/", out, capacity);
}

static int rom_read(const char *path, uint64_t offset, void *dest, size_t capacity,
	size_t *length)
{
	assert(!strcmp(path, "/roms/target.rom"));
	*length = 0;
	if(offset >= sizeof(console_rom)) return SOLAR_OS_NATIVE_OK;
	size_t available = sizeof(console_rom) - (size_t)offset;
	if(available > capacity) available = capacity;
	memcpy(dest, console_rom + offset, available);
	*length = available;
	return SOLAR_OS_NATIVE_OK;
}

static void *resize_stub(void *ptr, size_t size, uint32_t class, const char *tag)
{
	(void)class; (void)tag;
	free(ptr);
	return size ? malloc(size) : NULL;
}

static void *bank_stub(size_t count, size_t size, uint32_t class, const char *tag)
{
	(void)class; (void)tag;
	return calloc(count, size);
}

static int resolve_path_stub(const char *path, char *out, size_t capacity)
{
	return resolve_stub(current_directory, path, out, capacity);
}

static bool session_request_absent(void) { return false; }
static int display_size_stub(uint16_t *width, uint16_t *height)
{
	*width = 0; /* no host display: the console front-end serves the ROM */
	*height = 0;
	return SOLAR_OS_NATIVE_OK;
}
static bool display_take_redraw(void) { return false; }
static int display_acquire(solar_os_gfx_t **gfx)
{
	*gfx = (solar_os_gfx_t *)&reported;
	return SOLAR_OS_NATIVE_OK;
}
static int display_release(void) { return SOLAR_OS_NATIVE_OK; }
static int pointer_unavailable(solar_os_native_foreground_pointer_v1_t *pointer, bool *available)
{
	(void)pointer;
	*available = false;
	return SOLAR_OS_NATIVE_OK;
}
static int key_unavailable(solar_os_native_foreground_key_v1_t *key, bool *available)
{
	(void)key;
	*available = false;
	return SOLAR_OS_NATIVE_OK;
}
static uint64_t stub_time_us(void) { return 0; }
static void stub_sleep(unsigned ms) { (void)ms; }
static void stub_cooperate(void) {}
static void stub_exit_code(int code) { exit_code = code; }

static solar_os_gfx_color_t rgb_stub(uint8_t r, uint8_t g, uint8_t b)
{
	return (uint32_t)r << 16 | (uint32_t)g << 8 | b;
}

static const void *lookup_service(const char *name, uint32_t abi_version, uint32_t minimum_size)
{
	static const solar_os_native_fs_api_v1_t fs = {
		.abi_version = 1, .struct_size = sizeof(solar_os_native_fs_api_v1_t),
		.resolve = resolve_stub, .normalize = normalize_stub,
		.mount_point = mount_point_stub, .read_at = rom_read,
	};
	static const solar_os_native_memory_api_v1_t memory = {
		.abi_version = 1, .struct_size = sizeof(solar_os_native_memory_api_v1_t),
		.calloc_class = bank_stub, .realloc_class = resize_stub,
	};
	static const solar_os_native_foreground_api_v1_t foreground = {
		.abi_version = 1, .struct_size = sizeof(solar_os_native_foreground_api_v1_t),
		.resolve_path = resolve_path_stub, .video_dimensions = display_size_stub,
		.stop_requested = session_request_absent,
		.suspend_requested = session_request_absent,
		.console_gfx_take_redraw = display_take_redraw,
		.console_gfx_acquire = display_acquire,
		.console_gfx_release = display_release,
		.read_pointer = pointer_unavailable,
		.read_key = key_unavailable,
		.time_us = stub_time_us, .sleep_ms = stub_sleep,
		.cooperate = stub_cooperate, .set_exit_code = stub_exit_code,
	};
	static const solar_os_native_gfx_api_v1_t gfx = {
		.abi_version = 1, .struct_size = sizeof(solar_os_native_gfx_api_v1_t),
		.rgb = rgb_stub,
	};
	(void)minimum_size;
	if(abi_version != 1U) return NULL;
	if(!strcmp(name, "fs")) return &fs;
	if(!strcmp(name, "memory")) return &memory;
	if(!strcmp(name, "foreground")) return &foreground;
	if(!strcmp(name, "gfx")) return &gfx;
	return NULL;
}

static const solar_os_native_host_api_v1_t test_host = {
	.abi_version = SOLAR_OS_NATIVE_ABI_VERSION,
	.struct_size = sizeof(solar_os_native_host_api_v1_t),
	.target = "plumb-target-test",
	.write_utf8 = capture_write_utf8,
	.get_service = lookup_service,
};

const solar_os_native_host_api_v1_t *solar_os_native_host_v1(void)
{
	return &test_host;
}

static void
launch_args(char **argv, int argc, const char *expected, size_t expected_length)
{
	reset_report();
	const int status = uxn_entry(argc, argv);
	assert(status == 3);
	assert(exit_code == 3);
	assert(report_length == expected_length);
	assert(!memcmp(reported, expected, report_length));
}

/* String-literal wrapper: the expected output embeds NUL bytes, so the
 * length rides along as sizeof minus the terminator. */
#define launch(argv, argc, expected) \
	launch_args(argv, argc, expected, sizeof(expected) - 1)

int main(void)
{
	char argv0[] = "uxn";
	char arg_rom[] = "/roms/target.rom";
	char arg_path[] = "/sdcard/work/notes.md";
	char arg_position[] = "+12:3";
	char arg_mode[] = "mode=night";
	char arg_pad[] = "--gamepad";
	char arg_off[] = "mode=off";

	/* A plumb launch: path, position and app-facing keys ride as argv
	 * after the ROM path, one Console-framed argument each. */
	{
		char *argv[] = {argv0, arg_rom, arg_path, arg_position, arg_mode};
		launch(argv, 5,
			"S/sdcard/work/notes.md\n+12:3\nmode=nightE\n" CONSOLE_PROBE);
	}

	/* The --gamepad flag is the runner's own; it never reaches the ROM. */
	{
		char *argv[] = {argv0, arg_pad, arg_rom, arg_off};
		launch(argv, 4, "Smode=offE\n" CONSOLE_PROBE);
	}

	puts("uxn_plumb_target_test: ok");
	return 0;
}
