/* Verifies that the graphical runner reports the host display size to the
 * ROM through .Screen/width and .Screen/height before the reset vector runs.
 * The embedded probe ROM reads both ports at reset, writes the four raw
 * bytes to the Console and exits through System/state. The stub host reports
 * the LilyGO T-Deck Max surface: a 240x320 portrait e-paper canvas. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define main uxn_entry
#include "../src/main.c"
#undef main

/* LIT 22 DEI2, LIT 18 DEO (x2), LIT 24 DEI2, LIT 18 DEO (x2),
 * LIT 80, LIT 0f, DEO (System/state = 0x80), BRK. */
static const Uint8 probe_rom[] = {
	0x80, 0x22, 0x36, 0x80, 0x18, 0x17, 0x80, 0x18, 0x17,
	0x80, 0x24, 0x36, 0x80, 0x18, 0x17, 0x80, 0x18, 0x17,
	0x80, 0x80, 0x80, 0x0f, 0x17, 0x00,
};

static Uint8 reported[64];
static size_t report_length;
static int exit_code = -1;
static const char *current_directory = "/";

static int capture_write_utf8(const char *text, size_t len)
{
	assert(report_length + len <= sizeof(reported));
	memcpy(reported + report_length, text, len);
	report_length += len;
	return (int)len;
}

static int display_size(uint16_t *width, uint16_t *height)
{
	*width = 240; /* T-Deck Max: 240x320 portrait e-paper canvas */
	*height = 320;
	return SOLAR_OS_NATIVE_OK;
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
	if (strcmp(path, "/roms/probe.rom"))
		fprintf(stderr, "read_at path: [%s]\n", path);
	assert(!strcmp(path, "/roms/probe.rom"));
	*length = 0;
	if(offset >= sizeof(probe_rom)) return SOLAR_OS_NATIVE_OK;
	size_t available = sizeof(probe_rom) - (size_t)offset;
	if(available > capacity) available = capacity;
	memcpy(dest, probe_rom + offset, available);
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
		.resolve_path = resolve_path_stub, .video_dimensions = display_size,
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
	.target = "screen-size-test",
	.write_utf8 = capture_write_utf8,
	.get_service = lookup_service,
};

const solar_os_native_host_api_v1_t *solar_os_native_host_v1(void)
{
	return &test_host;
}

int main(void)
{
	char argv0[] = "uxn";
	char argv1[] = "/roms/probe.rom";
	char *argv[] = {argv0, argv1};
	const int status = uxn_entry(2, argv);

	/* The DEO pops the device address first, so the probe emits the low
	 * byte of each dimension before the high byte: 240 then 320. */
	assert(status == 0);
	assert(exit_code == 0);
	assert(report_length == 4);
	assert(reported[0] == 0xf0 && reported[1] == 0x00); /* .Screen/width  = 240 */
	assert(reported[2] == 0x40 && reported[3] == 0x01); /* .Screen/height = 320 */
	puts("uxn_screen_size_test: ok");
	return 0;
}
