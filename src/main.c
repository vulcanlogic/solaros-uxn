/* SolarOS Uxn module: Varvara 79K console core with a fs-service-backed
 * File device and foreground stdin/stdout. The vendored core lives in
 * vendor/uxn and is included from this single translation unit. */
#include "solar_os_key_codes.h"
#include "solar_os_input_types_v1.h"
#include "solar_os_native_abi.h"
#include "solar_os_native_app_abi.h"
#include "solar_os_native_client.h"
#include "solar_os_native_fs_abi.h"
#include <string.h>

#include "uxn_workspace.h"
#include "uxn_core.h"

static const solar_os_native_host_api_v1_t *host;
static const solar_os_native_fs_api_v1_t *fs_service;
static const solar_os_native_memory_api_v1_t *memory_service;
static const solar_os_native_foreground_api_v1_t *foreground;

SOLAR_OS_NATIVE_APP_MANIFEST = {
    .magic = SOLAR_OS_NATIVE_APP_MANIFEST_MAGIC,
    .lifecycle_abi = SOLAR_OS_NATIVE_APP_LIFECYCLE_ABI,
    .struct_size = sizeof(solar_os_native_app_manifest_v2_t),
    .app_class = SOLAR_OS_NATIVE_APP_CLASS_TUI,
    .flags = SOLAR_OS_NATIVE_APP_CONSOLE | SOLAR_OS_NATIVE_APP_POINTER_EVENTS |
        SOLAR_OS_NATIVE_APP_RESUMABLE,
    .worker_stack_bytes = 12288,
    .worker_priority = 2,
#ifdef UXN_CLI_MODE
    .minimum_psram_bytes = 128U * 1024U,
#else
    .minimum_psram_bytes = 384U * 1024U,
#endif
    .tick_interval_ms = 20,
#ifdef UXN_CLI_MODE
    /* The console runner never reports a Screen device: ROMs probing
     * .Screen/width at reset select their console front-end, as on
     * upstream uxncli. */
    .id = "uxncli",
    .summary = "Uxn Varvara console runner",
#else
    .id = "uxn",
    .summary = "Uxn Varvara console",
    .file_extensions = ".rom",
#endif
};

static char rom_path[SOLAR_OS_NATIVE_FS_PATH_MAX + 1];
static char guest_path[SOLAR_OS_NATIVE_FS_PATH_MAX + 1];
static char workspace_root[SOLAR_OS_NATIVE_FS_PATH_MAX + 1];
static char workspace_mount[SOLAR_OS_NATIVE_FS_PATH_MAX + 1];

/* strrchr is outside the component import set; scan locally. */
static const char *
last_slash(const char *path)
{
	const char *slash = NULL;
	while(*path)
		slash = *path == '/' ? path : slash, path++;
	return slash;
}

static void
workspace_note(void)
{
	if(foreground->resolve_path(".", workspace_root, sizeof(workspace_root)) == SOLAR_OS_NATIVE_OK &&
		fs_service->mount_point(workspace_root, workspace_mount, sizeof(workspace_mount)) == SOLAR_OS_NATIVE_OK &&
		uxn_workspace_prefix_cmp(workspace_root, workspace_mount, strlen(workspace_mount) + 1) != 0)
		return;

	/* A launch without a work directory, or from the root of a volume,
	 * gives the guest the ROM's own directory on that volume. */
	size_t length = (size_t)(last_slash(rom_path) - rom_path);
	if(!length) length = 1;
	memcpy(workspace_root, rom_path, length);
	workspace_root[length] = 0;
	if(fs_service->mount_point(workspace_root, workspace_mount, sizeof(workspace_mount)) != SOLAR_OS_NATIVE_OK)
		workspace_root[0] = 0;
}

static const char *
guest_resolve(const char *path)
{
	char mount[SOLAR_OS_NATIVE_FS_PATH_MAX + 1];
	if(!workspace_root[0] ||
		fs_service->resolve(workspace_root, path, guest_path, sizeof(guest_path)) != SOLAR_OS_NATIVE_OK ||
		!uxn_workspace_contains(workspace_root, guest_path, fs_service->normalize) ||
		fs_service->mount_point(guest_path, mount, sizeof(mount)) != SOLAR_OS_NATIVE_OK ||
		uxn_workspace_prefix_cmp(workspace_mount, mount, strlen(mount) + 1) != 0)
		return NULL;
	return guest_path;
}

/*
@| Console output ---------------------------------------------------- */

static char out_buffer[128];
static unsigned out_length;

static void
out_flush(void)
{
	if(out_length) {
		host->write_utf8(out_buffer, out_length);
		out_length = 0;
	}
}

void
uxn_platform_write_out(Uint8 c)
{
	out_buffer[out_length++] = (char)c;
	if(out_length == sizeof(out_buffer) || c == '\n') out_flush();
}

void
uxn_platform_write_err(Uint8 c)
{
	/* The module has one console stream; stderr joins stdout. */
	uxn_platform_write_out(c);
}

/*
@| ROM image --------------------------------------------------------- */

static bool rom_stream;
static uint64_t rom_offset;

int
uxn_platform_rom_open(const char *path)
{
	if(foreground->resolve_path(path, rom_path, sizeof(rom_path)) != SOLAR_OS_NATIVE_OK)
		return 0;
	workspace_note();
	rom_offset = 0;
	rom_stream = true;
	return 1;
}

int
uxn_platform_rom_read(Uint8 *dest, unsigned len)
{
	size_t read_length = 0;
	if(!rom_stream) return -1;
	if(fs_service->read_at(rom_path, rom_offset, dest, len, &read_length) !=
		SOLAR_OS_NATIVE_OK)
		return -1;
	rom_offset += read_length;
	return (int)read_length;
}

void
uxn_platform_rom_close(void)
{
	rom_stream = false;
}

/*
@| File device ------------------------------------------------------- */

typedef struct {
	bool stream_open, dir_open, plumb_sink;
	uint64_t offset;
	char path[SOLAR_OS_NATIVE_FS_PATH_MAX + 1];
	Uint8 read_buffer[1024];
	size_t read_index, read_count;
	uint32_t read_revision;
	uint64_t cursor;
	solar_os_native_fs_entry_v1_t entries[16];
	uint32_t count, index;
	bool more;
} platform_file_t;

static platform_file_t platform_files[2];

static platform_file_t *
file_state(unsigned id)
{
	return &platform_files[id & 1];
}

/*
@| Plumb producer ---------------------------------------------------- */

/* sys/plumb is a host-synthesized file: writes become drop messages for
 * the ROM's slug, reads see an empty file, and no Varvara device
 * semantics change. See doc/design/plumb.md, phase 3. */
#define PLUMB_MESSAGE_MAX 2048

static char plumb_stage[PLUMB_MESSAGE_MAX + 1];
static char plumb_built[PLUMB_MESSAGE_MAX + 1];
static const solar_os_native_plumb_api_v1_t *plumb_service;

static bool
plumb_is_sys(const char *path)
{
	size_t i;
	const char want[] = "sys/plumb";
	for(i = 0; i < sizeof(want) - 1U; i++)
		if(path[i] != want[i]) return false;
	return path[sizeof(want) - 1U] == 0;
}

static bool
plumb_text_equal(const char *a, const char *b)
{
	size_t i;
	for(i = 0; a[i] && a[i] == b[i]; i++);
	return a[i] == b[i];
}

static bool
plumb_available(void)
{
	return plumb_service != NULL && plumb_service->post != NULL;
}

/* The drop sender is the ROM's launch slug: the ROM file's basename
 * without .rom, lowercased onto the sender grammar. */
static void
plumb_slug(char *out, unsigned cap)
{
	const char *base = last_slash(rom_path);
	unsigned i = 0;
	base = base ? base + 1 : rom_path;
	while(*base && !(base[0] == '.' && plumb_text_equal(base, ".rom"))) {
		char c = *base;
		if(c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
		if((c < 'a' || c > 'z') && (c < '0' || c > '9') && c != '-') c = '-';
		if(i + 1U >= cap) break;
		out[i++] = c, base++;
	}
	if(!i) out[i++] = 'u', out[i++] = 'x', out[i++] = 'n';
	out[i] = 0;
}

static size_t
plumb_append(char *out, size_t cap, size_t used, const char *data, size_t length)
{
	if(used + length + 1U > cap) return 0;
	memcpy(out + used, data, length);
	out[used + length] = 0;
	return used + length;
}

/* Translate one path value into a host path. Relative values join the
 * workspace root; ROM-absolute values are workspace-rooted in ROM space
 * and translate under it; a host-absolute path inside the workspace, or
 * host content that arrived from outside (an existing file), passes
 * through verbatim. Anything that would leave the workspace is
 * dropped-malformed. Returns the host-path length or 0 on failure. */
static size_t
plumb_host_path(const char *value, size_t length, char *out, size_t cap)
{
	char item[SOLAR_OS_NATIVE_FS_PATH_MAX + 1];
	char candidate[SOLAR_OS_NATIVE_FS_PATH_MAX + 1];
	size_t used = 0;
	if(!length || length > SOLAR_OS_NATIVE_FS_PATH_MAX) return 0;
	memcpy(item, value, length);
	item[length] = 0;
	if(item[0] == '/') {
		if(uxn_workspace_contains(workspace_root, item, fs_service->normalize)) {
			if(length + 1U > cap) return 0;
			memcpy(out, item, length), out[length] = 0;
			return length;
		}
		solar_os_native_fs_metadata_v1_t metadata;
		if(fs_service->stat(item, &metadata) == SOLAR_OS_NATIVE_OK &&
			metadata.type == SOLAR_OS_NATIVE_FS_FILE) {
			if(length + 1U > cap) return 0;
			memcpy(out, item, length), out[length] = 0;
			return length;
		}
		used = plumb_append(candidate, sizeof(candidate), 0,
			workspace_root, strlen(workspace_root));
		if(workspace_root[strlen(workspace_root) - 1U] != '/')
			used = plumb_append(candidate, sizeof(candidate), used, "/", 1);
		used = plumb_append(candidate, sizeof(candidate), used, item + 1, length - 1);
	} else {
		used = plumb_append(candidate, sizeof(candidate), 0,
			workspace_root, strlen(workspace_root));
		if(workspace_root[strlen(workspace_root) - 1U] != '/')
			used = plumb_append(candidate, sizeof(candidate), used, "/", 1);
		used = plumb_append(candidate, sizeof(candidate), used, item, length);
	}
	if(!used) return 0;
	if(fs_service->normalize(candidate, out, cap) != SOLAR_OS_NATIVE_OK) return 0;
	if(!uxn_workspace_contains(workspace_root, out, fs_service->normalize)) return 0;
	return strlen(out);
}

/* Rewrite the message: resolve path values into host paths, record the
 * workspace root as wdir, carry the rest verbatim. Returns the built
 * length or 0 on failure. */
static size_t
plumb_line_value(const char *line, size_t length, const char *key,
	size_t key_length, const char **value)
{
	size_t i;
	if(length < key_length || line[0] == ':') return 0;
	for(i = 0; i < key_length; i++)
		if(line[i] != key[i]) return 0;
	if(length < key_length + 1U || line[key_length] != ':') return 0;
	*value = line + key_length + 1U;
	return length - key_length - 1U;
}

/* Trim one path value of surrounding space or tab; returns the trimmed
 * length, moving *value forward. */
static size_t
plumb_trim(const char **value, size_t length)
{
	while(length && (**value == ' ' || **value == '\t')) (*value)++, length--;
	while(length && ((*value)[length - 1U] == ' ' || (*value)[length - 1U] == '\t'))
		length--;
	return length;
}

/* Rewrite the message for the host drop: resolve path values into host
 * paths, record the workspace root as wdir (adding it when the ROM did
 * not), carry every other header and the body verbatim. Returns the
 * built length or 0 on failure. */
static size_t
plumb_build(const char *src, size_t length)
{
	size_t used = 0, i = 0;
	bool seen_wdir = false;
	while(i < length) {
		size_t line_start = i;
		while(i < length && src[i] != '\n') i++;
		size_t line_length = i - line_start;
		bool had_newline = i < length;
		if(had_newline) i++;
		if(line_length && src[line_start + line_length - 1U] == '\r') line_length--;
		if(!line_length) {
			/* Blank line: the body follows verbatim. Record the workspace
			 * root when the ROM did not. */
			if(!seen_wdir) {
				used = plumb_append(plumb_built, sizeof(plumb_built), used, "wdir:", 5U);
				used = plumb_append(plumb_built, sizeof(plumb_built), used,
					workspace_root, strlen(workspace_root));
				used = plumb_append(plumb_built, sizeof(plumb_built), used, "\n", 1);
			}
			used = plumb_append(plumb_built, sizeof(plumb_built), used, "\n", 1);
			if(had_newline && i < length)
				used = plumb_append(plumb_built, sizeof(plumb_built), used,
					src + i, length - i);
			return used;
		}
		const char *value;
		size_t value_length;
		if(plumb_line_value(src + line_start, line_length, "wdir", 4U, &value)) {
			seen_wdir = true;
			used = plumb_append(plumb_built, sizeof(plumb_built), used, "wdir:", 5U);
			used = plumb_append(plumb_built, sizeof(plumb_built), used,
				workspace_root, strlen(workspace_root));
			if(had_newline) used = plumb_append(plumb_built, sizeof(plumb_built), used, "\n", 1);
			continue;
		}
		value_length = plumb_line_value(src + line_start, line_length,
			"path", 4U, &value);
		if(value_length) {
			value_length = plumb_trim(&value, value_length);
			if(value_length) {
				char host[SOLAR_OS_NATIVE_FS_PATH_MAX + 1];
				size_t host_length = plumb_host_path(value, value_length,
					host, sizeof(host));
				if(!host_length) return 0;
				used = plumb_append(plumb_built, sizeof(plumb_built), used, "path:", 5U);
				used = plumb_append(plumb_built, sizeof(plumb_built), used, host, host_length);
				if(had_newline) used = plumb_append(plumb_built, sizeof(plumb_built), used, "\n", 1);
				continue;
			}
		}
		used = plumb_append(plumb_built, sizeof(plumb_built), used,
			src + line_start, line_length);
		if(had_newline) used = plumb_append(plumb_built, sizeof(plumb_built), used, "\n", 1);
	}
	if(!seen_wdir) {
		used = plumb_append(plumb_built, sizeof(plumb_built), used, "wdir:", 5U);
		used = plumb_append(plumb_built, sizeof(plumb_built), used,
			workspace_root, strlen(workspace_root));
		used = plumb_append(plumb_built, sizeof(plumb_built), used, "\n", 1);
	}
	return used;
}

/* Stage the pending message into the host drop with the staged-rename
 * protocol, retrying the rename once after the startup sweep race.
 * Returns the staged length or 0. */
static unsigned
plumb_dispatch(unsigned len)
{
	char sender[26];
	size_t built;
	if(!len || len > PLUMB_MESSAGE_MAX) return 0;
	if(!plumb_available()) return 0;
	built = plumb_build(plumb_stage, len);
	if(!built) return 0;
	plumb_slug(sender, sizeof(sender));
	/* Signal the dispatcher: it validates, stages the drop slot, and
	 * wakes its consumer, which routes and launches the target. The
	 * signal itself carries no routing knowledge. */
	if(plumb_service->post(sender, plumb_built, built) != SOLAR_OS_NATIVE_OK)
		return 0;
	return len;
}

/* The pending message: bytes accepted from the ROM's write DEO2, staged
 * at the next VM event boundary (SPEC.md §2.3: hosts consume control
 * files only between VM events, one message pending per control file). A
 * zero-length write stages nothing; a write past the message cap marks
 * the pending message dead — the ROM still sees the bytes accepted, the
 * host never stages it (rejected, never retried). A fresh (truncating)
 * name write replaces the pending message. */
static size_t plumb_pending_length;
static bool plumb_pending_dead;

static void
plumb_poll(void)
{
	if(!plumb_pending_length) return;
	if(!plumb_pending_dead) (void)plumb_dispatch((unsigned)plumb_pending_length);
	plumb_pending_length = 0;
	plumb_pending_dead = false;
}

unsigned
uxn_platform_file_stat(const char *path, unsigned *size, unsigned *dir)
{
	const char *resolved;
	solar_os_native_fs_metadata_v1_t metadata;
	*size = 0, *dir = 0;
	if(plumb_is_sys(path)) {
		/* Write-only synthetic file: present with its pending size when the
		 * plumb service is up, missing-path behavior when it is not. */
		if(!plumb_available()) return 0;
		*size = (unsigned)plumb_pending_length;
		return 1;
	}
	resolved = guest_resolve(path);
	if(!resolved) return 0;
	if(fs_service->stat(resolved, &metadata) != SOLAR_OS_NATIVE_OK) return 0;
	*size = (unsigned)metadata.bytes;
	*dir = metadata.type == SOLAR_OS_NATIVE_FS_DIRECTORY;
	return 1;
}

unsigned
uxn_platform_file_open_read(unsigned id, const char *path)
{
	platform_file_t *file = file_state(id);
	const char *resolved;
	solar_os_native_fs_metadata_v1_t metadata;
	if(plumb_is_sys(path))
		return UXN_FILE_NONE; /* write-only: reads fail honestly */
	resolved = guest_resolve(path);
	if(!resolved) return UXN_FILE_NONE;
	file->stream_open = false, file->dir_open = false, file->plumb_sink = false;
	file->offset = 0, file->index = 0, file->count = 0, file->more = false;
	file->read_index = 0, file->read_count = 0;
	if(fs_service->stat(resolved, &metadata) != SOLAR_OS_NATIVE_OK) return UXN_FILE_NONE;
	if(metadata.type == SOLAR_OS_NATIVE_FS_DIRECTORY) {
		memcpy(file->path, resolved, sizeof(file->path));
		file->dir_open = true;
		file->cursor = 0;
		file->more = true;
		return UXN_FILE_DIR;
	}
	memcpy(file->path, resolved, sizeof(file->path));
	file->stream_open = true;
	return UXN_FILE_FILE;
}

unsigned
uxn_platform_file_open_write(unsigned id, const char *path, unsigned append)
{
	platform_file_t *file = file_state(id);
	const char *resolved;
	file->stream_open = false, file->dir_open = false, file->plumb_sink = false;
	if(plumb_is_sys(path)) {
		if(!plumb_available()) return UXN_FILE_NONE;
		file->plumb_sink = true;
		file->stream_open = true;
		file->offset = append ? plumb_pending_length : 0;
		if(!append) plumb_pending_dead = false;
		file->read_index = 0, file->read_count = 0;
		return UXN_FILE_FILE;
	}
	resolved = guest_resolve(path);
	if(!resolved) return UXN_FILE_NONE;
	file->offset = 0;
	file->read_index = 0, file->read_count = 0;
	if(append) {
		solar_os_native_fs_metadata_v1_t metadata;
		int result = fs_service->stat(resolved, &metadata);
		if(result == SOLAR_OS_NATIVE_OK) {
			if(metadata.type != SOLAR_OS_NATIVE_FS_FILE) return UXN_FILE_NONE;
			file->offset = metadata.bytes;
		} else if(result != SOLAR_OS_NATIVE_ERROR_NOT_FOUND)
			return UXN_FILE_NONE;
	} else {
		int result = fs_service->truncate(resolved, 0);
		if(result != SOLAR_OS_NATIVE_OK && result != SOLAR_OS_NATIVE_ERROR_NOT_FOUND)
			return UXN_FILE_NONE;
	}
	memcpy(file->path, resolved, sizeof(file->path));
	file->stream_open = true;
	return UXN_FILE_FILE;
}

unsigned
uxn_platform_file_read(unsigned id, Uint8 *dest, unsigned len)
{
	platform_file_t *file = file_state(id);
	size_t read_length = 0;
	if(!file->stream_open || !len) return 0;
	if(file->plumb_sink) return 0;
	if(len < sizeof(file->read_buffer) && solar_os_native_fs_has_revision(fs_service)) {
		const uint32_t revision = fs_service->revision();
		if(file->read_revision != revision || file->read_count - file->read_index < len) {
			/* read_at opens and seeks for each call. Batch small guest reads
			 * but discard prefetched bytes after a storage mutation. */
			file->read_revision = revision;
			file->read_index = 0, file->read_count = 0;
			if(fs_service->read_at(file->path, file->offset, file->read_buffer,
				sizeof(file->read_buffer), &file->read_count) != SOLAR_OS_NATIVE_OK) {
				file->read_count = 0;
				return 0;
			}
		}
		read_length = file->read_count - file->read_index;
		if(read_length > len) read_length = len;
		memcpy(dest, file->read_buffer + file->read_index, read_length);
		file->read_index += read_length;
	} else {
		file->read_index = 0, file->read_count = 0;
		if(fs_service->read_at(file->path, file->offset, dest, len, &read_length) !=
			SOLAR_OS_NATIVE_OK)
			return 0;
	}
	file->offset += read_length;
	return (unsigned)read_length;
}

unsigned
uxn_platform_file_write(unsigned id, const Uint8 *src, unsigned len)
{
	platform_file_t *file = file_state(id);
	size_t written = 0;
	if(!file->stream_open) return 0;
	if(file->plumb_sink) {
		if(!len) return 0;
		if(file->offset + len > PLUMB_MESSAGE_MAX) {
			/* Over the message cap: the pending message is dead; the ROM
			 * still sees the bytes accepted, the host never stages it. */
			plumb_pending_dead = true;
			plumb_pending_length = 0;
			file->offset += len;
			return len;
		}
		memcpy(plumb_stage + file->offset, src, len);
		plumb_pending_length = file->offset + len;
		file->offset += len;
		return len;
	}
	if(fs_service->write_at(file->path, file->offset, src, len, true, &written) !=
		SOLAR_OS_NATIVE_OK)
		written = 0;
	file->offset += written;
	return (unsigned)written;
}

unsigned
uxn_platform_dir_entry(unsigned id, char *name, unsigned name_cap, unsigned *size,
	unsigned *dir)
{
	platform_file_t *file = file_state(id);
	if(!file->dir_open) return 0;
	while(file->index >= file->count) {
		if(!file->more) return 0;
		file->count = 0, file->index = 0;
		if(fs_service->scandir(file->path, file->cursor, 16, file->entries,
			&file->count, &file->cursor, &file->more) != SOLAR_OS_NATIVE_OK)
			return 0;
	}
	{
		solar_os_native_fs_entry_v1_t *entry = &file->entries[file->index++];
		size_t i = 0;
		while(entry->name[i] && i < name_cap - 1)
			name[i] = entry->name[i], i++;
		name[i] = 0;
		*size = (unsigned)entry->metadata.bytes;
		*dir = entry->metadata.type == SOLAR_OS_NATIVE_FS_DIRECTORY;
	}
	return 1;
}

void
uxn_platform_file_close(unsigned id)
{
	platform_file_t *file = file_state(id);
	file->stream_open = false, file->dir_open = false, file->plumb_sink = false;
	file->read_index = 0, file->read_count = 0;
}

unsigned
uxn_platform_file_delete(const char *path)
{
	const char *resolved = guest_resolve(path);
	if(!resolved) return 0;
	return fs_service->remove(resolved, false) == SOLAR_OS_NATIVE_OK;
}

unsigned
uxn_platform_file_make_dirs(const char *path)
{
	const char *resolved;
	const char *slash;
	char parent[SOLAR_OS_NATIVE_FS_PATH_MAX + 1];
	if(plumb_is_sys(path)) return 1; /* synthetic: nothing to create */
	resolved = guest_resolve(path);
	if(!resolved) return 0;
	slash = last_slash(resolved);
	if(!slash) return 1;
	{
		size_t length = (size_t)(slash - resolved);
		if(length >= sizeof(parent)) return 0;
		if(length == 0) return 1; /* directly under the root: nothing to create */
		memcpy(parent, resolved, length);
		parent[length] = 0;
	}
	return fs_service->mkdir(parent, true, true) == SOLAR_OS_NATIVE_OK;
}

/*
@| Datetime ---------------------------------------------------------- */

void
uxn_platform_datetime(UxnDatetime *datetime)
{
	solar_os_native_foreground_calendar_v1_t calendar = {0};
	uint8_t rtc[5] = {0};
	datetime->year = 0, datetime->mon = 0, datetime->day = 0, datetime->hou = 0,
		datetime->min = 0, datetime->sec = 0, datetime->wday = 0,
		datetime->yday = 0, datetime->dst = 0;
	if(foreground->calendar_read(&calendar) != SOLAR_OS_NATIVE_OK) return;
	datetime->year = calendar.year;
	datetime->mon = calendar.month ? calendar.month - 1 : 0;
	datetime->day = calendar.day;
	datetime->hou = calendar.hour;
	datetime->min = calendar.minute;
	datetime->sec = calendar.second;
	datetime->wday = calendar.weekday;
	if(foreground->rtc_read(rtc) == SOLAR_OS_NATIVE_OK)
		datetime->yday = rtc[3] | (rtc[4] << 8);
}

/*
@| Guest bulk memory ------------------------------------------------ */

void *
uxn_platform_realloc(void *ptr, unsigned size)
{
	return memory_service->realloc_class(ptr, size,
		SOLAR_OS_MEMORY_EXTERNAL_PREFERRED, "uxn-screen");
}

void *
uxn_platform_bank_alloc(unsigned size)
{
	return memory_service->calloc_class(1, size, SOLAR_OS_MEMORY_EXTERNAL_REQUIRED, "uxn-bank");
}

void
uxn_platform_bank_free(void *bank)
{
	memory_service->free(bank);
}

/*
@| Screen presentation ---------------------------------------------- */

#define SCREEN_FPS 60U

static const solar_os_native_gfx_api_v1_t *graphics;
static solar_os_gfx_t *screen_gfx;
static solar_os_display_rect_t screen_viewport;
static bool screen_presented_once;
static uint16_t screen_surface_width, screen_surface_height, screen_background;
static uint16_t screen_source_width, screen_source_height;
static uint16_t screen_palette[4];
static solar_os_gfx_color_t screen_colors[4];

void
uxn_platform_screen_palette(const Uint8 *colors)
{
	for(unsigned i = 0; i < 4; i++) {
		uint8_t r = colors[i * 3] * 17U, g = colors[i * 3 + 1] * 17U, b = colors[i * 3 + 2] * 17U;
		screen_palette[i] = (uint16_t)(((r & 0xf8U) << 8) | ((g & 0xfcU) << 3) | (b >> 3));
		if(graphics) screen_colors[i] = graphics->rgb(r, g, b);
	}
}

static solar_os_display_rect_t
screen_fit(unsigned width, unsigned height, unsigned surface_width, unsigned surface_height)
{
	unsigned draw_width = width, draw_height = height;
	if(draw_width > surface_width || draw_height > surface_height) {
		if(width * surface_height > height * surface_width) {
			draw_width = surface_width;
			draw_height = (height * surface_width + width / 2) / width;
		} else {
			draw_height = surface_height;
			draw_width = (width * surface_height + height / 2) / height;
		}
		if(!draw_width) draw_width = 1;
		if(!draw_height) draw_height = 1;
	}
	return (solar_os_display_rect_t){
		.x = (int)(surface_width - draw_width) / 2,
		.y = (int)(surface_height - draw_height) / 2,
		.width = (int)draw_width,
		.height = (int)draw_height,
	};
}

int
uxn_platform_screen_open(unsigned width, unsigned height)
{
	return graphics && width <= 1024U && height <= 1024U;
}

void
uxn_platform_screen_close(void)
{
	if(screen_gfx) (void)foreground->console_gfx_release();
	screen_gfx = NULL;
	screen_presented_once = false;
}

void
uxn_platform_screen_present(const Uint8 *pixels, unsigned width, unsigned height)
{
	uint16_t surface_width, surface_height;
	if(!graphics || !pixels || !width || !height ||
		foreground->video_dimensions(&surface_width, &surface_height) != SOLAR_OS_NATIVE_OK ||
		!surface_width || !surface_height)
		return;
	if(!screen_gfx && foreground->console_gfx_acquire(&screen_gfx) != SOLAR_OS_NATIVE_OK)
		return;

	const solar_os_display_rect_t viewport = screen_fit(width, height, surface_width, surface_height);
	const bool clear = !screen_presented_once || screen_surface_width != surface_width ||
		screen_surface_height != surface_height || screen_viewport.x != viewport.x ||
		screen_viewport.y != viewport.y || screen_viewport.width != viewport.width ||
		screen_viewport.height != viewport.height || screen_background != screen_palette[0];
	const size_t size = ((size_t)width * height + 3U) / 4U;
	const solar_os_display_raster_t frame = {
		.data = pixels, .data_size = size, .palette_rgb565 = screen_palette, .palette_size = 4,
		.source_width = width, .source_height = height, .source_stride = width / 4U,
		.x = viewport.x, .y = viewport.y, .width = viewport.width, .height = viewport.height,
		.format = SOLAR_OS_DISPLAY_FORMAT_INDEX2, .clear_background = clear,
	};
	/* Direct scanout takes a row stride. The canvas path also accepts odd
	 * widths, for which the guest's packed rows can share a byte. */
	if(width % 4U || !graphics->supports_frame_format(screen_gfx, frame.format) ||
		graphics->present_frame(screen_gfx, &frame) != SOLAR_OS_NATIVE_OK) {
		if(clear) graphics->clear(screen_gfx, screen_colors[0]);
		graphics->bitmap_2bpp_scaled(screen_gfx, viewport.x, viewport.y, viewport.width,
			viewport.height, pixels, size, width, height, screen_colors);
		graphics->present(screen_gfx);
	}
	screen_viewport = viewport;
	screen_surface_width = surface_width, screen_surface_height = surface_height;
	screen_source_width = width, screen_source_height = height;
	screen_background = screen_palette[0];
	screen_presented_once = true;
}

/*
@| Pointer ----------------------------------------------------------- */

int
uxn_platform_read_pointer(int *x, int *y, unsigned *buttons)
{
	solar_os_native_foreground_pointer_v1_t pointer;
	bool available;
	if(!graphics || foreground->read_pointer(&pointer, &available) != SOLAR_OS_NATIVE_OK || !available)
		return 0;
	if(pointer.reset) {
		*x = peek2(&dev[0x92]), *y = peek2(&dev[0x94]), *buttons = 0;
		return dev[0x96] != 0;
	}
	if(pointer.mode != SOLAR_OS_NATIVE_POINTER_ABSOLUTE || !screen_presented_once ||
		screen_viewport.width <= 0 || screen_viewport.height <= 0)
		return 0;
	int px = pointer.x - screen_viewport.x, py = pointer.y - screen_viewport.y;
	const bool inside = px >= 0 && py >= 0 && px < screen_viewport.width && py < screen_viewport.height;
	if(px < 0) px = 0;
	if(py < 0) py = 0;
	if(px >= screen_viewport.width) px = screen_viewport.width - 1;
	if(py >= screen_viewport.height) py = screen_viewport.height - 1;
	*x = px * screen_source_width / screen_viewport.width;
	*y = py * screen_source_height / screen_viewport.height;
	/* SolarOS reports left/right; Varvara's right button is bit 2. */
	*buttons = inside ? (pointer.buttons & 1U) | ((pointer.buttons & 2U) << 1) : 0;
	return *x != peek2(&dev[0x92]) || *y != peek2(&dev[0x94]) || *buttons != dev[0x96];
}

/*
@| Input / frame loop ------------------------------------------------ */

/* Varvara Controller modifier bits (Ctrl/Alt/Shift/Home share the A, B,
 * Select and Start masks per the spec). */
#define VARVARA_MOD_CTRL 0x01U
#define VARVARA_MOD_ALT 0x02U
#define VARVARA_MOD_SHIFT 0x04U
#define VARVARA_MOD_HOME 0x08U

static bool gamepad_keys;
static Uint8 gamepad_buttons;

static Uint8
key_modifiers(const solar_os_native_foreground_key_v1_t *key)
{
	Uint8 mods = 0;
	if(key->modifiers & (SOLAR_OS_INPUT_MOD_LEFT_CTRL | SOLAR_OS_INPUT_MOD_RIGHT_CTRL))
		mods |= VARVARA_MOD_CTRL;
	if(key->modifiers & (SOLAR_OS_INPUT_MOD_LEFT_ALT | SOLAR_OS_INPUT_MOD_RIGHT_ALT))
		mods |= VARVARA_MOD_ALT;
	if(key->modifiers & (SOLAR_OS_INPUT_MOD_LEFT_SHIFT | SOLAR_OS_INPUT_MOD_RIGHT_SHIFT))
		mods |= VARVARA_MOD_SHIFT;
	if(key->modifiers & (SOLAR_OS_INPUT_MOD_LEFT_GUI | SOLAR_OS_INPUT_MOD_RIGHT_GUI))
		mods |= VARVARA_MOD_HOME;
	return mods;
}

static void
handle_key(const solar_os_native_foreground_key_v1_t *key)
{
	const Uint8 mods = key_modifiers(key);
	const bool released = key->action == SOLAR_OS_NATIVE_FOREGROUND_KEY_RELEASE;
	const bool repeated = key->action == SOLAR_OS_NATIVE_FOREGROUND_KEY_REPEAT;
	Uint8 direction = 0;
	if(key->reset) {
		gamepad_buttons = 0;
		uxn_cli_buttons(0);
		return;
	}
	if(gamepad_keys && (key->key == 'z' || key->key == 'Z' ||
		key->key == 'x' || key->key == 'X')) {
		const Uint8 button = key->key == 'z' || key->key == 'Z' ? VARVARA_MOD_CTRL : VARVARA_MOD_ALT;
		if(!repeated) {
			gamepad_buttons = released ? gamepad_buttons & (Uint8)~button : gamepad_buttons | button;
			uxn_cli_buttons((dev[0x82] & 0xf0) | mods | gamepad_buttons);
		}
		return;
	}
	/* A physical modifier release can have a zero modifier mask. The
	 * event's HID usage still identifies it as a modifier transition. */
	if(key->key == 0 && (mods || (key->usage >= 0xe0 && key->usage <= 0xe7))) {
		uxn_cli_buttons((dev[0x82] & 0xf0) | mods | gamepad_buttons);
		return;
	}
	switch(key->key) {
	case SOLAR_OS_KEY_UP:
	case SOLAR_OS_KEY_CTRL_UP:
	case SOLAR_OS_KEY_SHIFT_UP:
	case SOLAR_OS_KEY_CTRL_SHIFT_UP:
		direction = CONTROLLER_UP;
		break;
	case SOLAR_OS_KEY_DOWN:
	case SOLAR_OS_KEY_CTRL_DOWN:
	case SOLAR_OS_KEY_SHIFT_DOWN:
	case SOLAR_OS_KEY_CTRL_SHIFT_DOWN:
		direction = CONTROLLER_DOWN;
		break;
	case SOLAR_OS_KEY_LEFT:
	case SOLAR_OS_KEY_CTRL_LEFT:
	case SOLAR_OS_KEY_SHIFT_LEFT:
	case SOLAR_OS_KEY_CTRL_SHIFT_LEFT:
		direction = CONTROLLER_LEFT;
		break;
	case SOLAR_OS_KEY_RIGHT:
	case SOLAR_OS_KEY_CTRL_RIGHT:
	case SOLAR_OS_KEY_SHIFT_RIGHT:
	case SOLAR_OS_KEY_CTRL_SHIFT_RIGHT:
		direction = CONTROLLER_RIGHT;
		break;
	default: break;
	}
	if(direction) {
		if(!repeated) uxn_cli_button(direction, !released);
		return;
	}
	if(released) return;
	if(key->key == SOLAR_OS_KEY_APP_EXIT) {
		dev[0x0f] |= 0x80U;
		return;
	}
	/* Printable characters and control keys reach the Controller device
	 * only, matching upstream uxn2 keyboard semantics: SDL_TEXTINPUT feeds
	 * controller_key and never the Console stream. Bridging keys into the
	 * Console as well double-delivers text into ROMs that set both
	 * vectors. The console runner feeds them into the Console stream
	 * instead, like upstream uxncli's stdin. SolarOS marks Enter as '\n'
	 * while the 79K Controller delivers it as '\r' (upstream get_key
	 * passes the raw SDL keysym). */
	{
		Uint8 ch = key->key;
#ifndef UXN_CLI_MODE
		if(ch == '\n') ch = '\r';
#endif
		if(ch >= 32 || ch == '\n' || ch == '\r' ||
			ch == 0x08 || ch == 0x1b) {
#ifdef UXN_CLI_MODE
			console_input(ch, CONSOLE_STD);
#else
			uxn_cli_key(ch, mods | gamepad_buttons);
#endif
		}
	}
}

static void
drain_input(void)
{
	solar_os_native_foreground_key_v1_t key;
	bool available;
	while(!dev[0x0f] && foreground->read_key(&key, &available) == SOLAR_OS_NATIVE_OK &&
		available)
		handle_key(&key);
}

static int
check_session(void)
{
	if(foreground->stop_requested()) return 0;
	if(foreground->suspend_requested()) {
		gamepad_buttons = 0;
		dev[0x82] = 0;
		dev[0x96] = 0;
		if(foreground->suspend() != SOLAR_OS_NATIVE_OK) {
			dev[0x0f] = 0x81;
			return 0;
		}
		screen_presented_once = false;
		screen_gfx = NULL;
		screen_reqdraw = 1;
		if(foreground->stop_requested()) return 0;
	}
	if(screen_gfx && solar_os_native_foreground_has_console_gfx_take_redraw(foreground) &&
		foreground->console_gfx_take_redraw()) {
		screen_presented_once = false;
		screen_reqdraw = 1;
	}
	return 1;
}

int
uxn_platform_eval_continue(void)
{
	foreground->cooperate();
	return check_session();
}

int
main(int argc, char **argv)
{
	if(!(host = solar_os_native_host_get(
		SOLAR_OS_NATIVE_THROUGH(solar_os_native_host_api_v1_t, write_utf8))) ||
		!host->get_service || !host->write_utf8)
		return 1;
	fs_service = solar_os_native_fs_get(host->get_service,
		SOLAR_OS_NATIVE_THROUGH(solar_os_native_fs_api_v1_t, truncate));
	foreground = solar_os_native_foreground_get(host->get_service,
		SOLAR_OS_NATIVE_THROUGH(solar_os_native_foreground_api_v1_t, console_gfx_release));
	memory_service = solar_os_native_memory_get(host->get_service,
		SOLAR_OS_NATIVE_THROUGH(solar_os_native_memory_api_v1_t, realloc_class));
	/* Optional: without it sys/plumb behaves like a missing file and the
	 * ROM continues standalone (plumb_available(), doc/design/plumb.md). */
	plumb_service = solar_os_native_plumb_get(host->get_service,
		SOLAR_OS_NATIVE_THROUGH(solar_os_native_plumb_api_v1_t, post));
	if(!fs_service || !memory_service || !foreground) {
		static const char message[] = "Uxn requires a compatible SolarOS firmware.\n";
		host->write_utf8(message, sizeof(message) - 1U);
		return 1;
	}
	int rom_index = 1;
#ifndef UXN_CLI_MODE
	gamepad_keys = argc > 1 &&
		uxn_workspace_prefix_cmp(argv[1], "--gamepad", sizeof("--gamepad")) == 0;
	if(gamepad_keys) ++rom_index;
	static const char usage[] = "usage: uxn [--gamepad] file.rom [args..]\n";
#else
	static const char usage[] = "usage: uxncli file.rom [args..]\n";
#endif
	if(argc <= rom_index) {
		host->write_utf8(usage, sizeof(usage) - 1U);
		return 1;
	}
	if(!system_boot(argv[rom_index], argc > rom_index + 1)) {
		static const char message[] = "Could not load ROM.\n";
		out_flush();
		host->write_utf8(message, sizeof(message) - 1U);
		return 1;
	}
	/* Screen front-ends probe .Screen/width at reset to choose GUI vs
	 * console mode; upstream uxn2 pre-resizes to 512x320 before eval.
	 * Report the host display surface so GUI ROMs lay out to it; on a
	 * console-only session the device stays zeroed, which reports no
	 * screen and selects the console front-end, as on uxncli. The
	 * uxncli runner never reports a screen regardless of session. */
#ifndef UXN_CLI_MODE
	graphics = solar_os_native_gfx_get(host->get_service,
		SOLAR_OS_NATIVE_THROUGH(solar_os_native_gfx_api_v1_t, present));
	{
		const Uint8 defaults[12] = {15, 15, 15, 0, 0, 0, 7, 7, 7, 0, 0, 0};
		Uint16 w = 0, h = 0;
		uxn_platform_screen_palette(defaults);
		if(graphics && foreground->video_dimensions(&w, &h) == SOLAR_OS_NATIVE_OK && w && h) {
			screen_resize(w, h);
			screen_reqdraw = 0;
		}
	}
#endif
	const bool booted = uxn_eval(0x100);
	plumb_poll(); /* the reset vector may have written sys/plumb */
	if(booted && !dev[0x0f]) uxn_cli_args(argc - rom_index - 1, argv + rom_index + 1);
	if(booted && screen_reqdraw && !dev[0x0f] && check_session()) screen_redraw();
	if(booted && (screen_gfx || console_vector || screen_vector || controller_vector || mouse_vector)) {
		uint64_t next_frame_us = foreground->time_us();
		while(!dev[0x0f] && check_session()) {
			const uint64_t now = foreground->time_us();
			plumb_poll(); /* between VM events */
			drain_input();
			{
				int px, py;
				unsigned buttons;
				if(uxn_platform_read_pointer(&px, &py, &buttons))
					uxn_cli_mouse(px, py, buttons);
			}
			if(screen_vector && now >= next_frame_us) {
				uxn_cli_frame();
				next_frame_us = now + 16667U;
			} else if(screen_reqdraw) {
				screen_redraw();
			}
			foreground->cooperate();
			foreground->sleep_ms(screen_vector ? 2 : 10);
		}
	}
	out_flush();
	plumb_poll(); /* a ROM exiting right after a write still dispatches */
	screen_release();
	system_release_banks();
	{
		const unsigned int status = dev[0x0f] & 0x7f;
		foreground->set_exit_code((int)status);
		return (int)status;
	}
}
