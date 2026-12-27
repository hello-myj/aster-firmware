/* SPDX-License-Identifier: MIT */
#include "aster_pkg_format.h"
#include "aster_perms.h"
#include "aster_bytes.h"
#include <aster/system.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

static const char *find_key(const char *json, const char *key);

static void report(const aster_pkg_policy_t *policy, bool error, const char *format, ...)
{
	if (!policy->diagnostic)
		return;
	char message[192];
	va_list args;
	va_start(args, format);
	vsnprintf(message, sizeof(message), format, args);
	va_end(args);
	policy->diagnostic(error, message);
}

bool aster_pkg_in_bounds(uint32_t off, size_t len, size_t total, size_t base)
{
	/* Not `(size_t)off + len <= total`: an app-supplied u32 offset near
	 * SIZE_MAX wraps that sum back into range, and every caller then
	 * reads img + off. Compare against the remainder instead, which
	 * cannot wrap once off itself is known to be in range. */
	const size_t o = off;

	return o >= base && o <= total && len <= total - o;
}

/* Parse the same major.minor[.patch] representation used by the SDK. */
static bool parse_abi(const char *text, uint32_t *packed)
{
	uint32_t version = 0;
	for (int shift = 16; shift >= 0; shift -= 8) {
		if (*text < '0' || *text > '9')
			return false;
		unsigned part = 0, digits = 0;
		while (*text >= '0' && *text <= '9') {
			part = part * 10u + (unsigned)(*text++ - '0');
			if (++digits > 3 || part > 255)
				return false;
		}
		version |= part << shift;
		if (!*text && shift != 16) {
			*packed = version;
			return true;
		}
		if (*text++ != '.')
			return false;
	}
	return false;
}

bool aster_pkg_abi_allowed(uint32_t device, const char *minimum, const char *target)
{
	uint32_t min, built;
	return minimum && target && parse_abi(minimum, &min) && parse_abi(target, &built) &&
	       (device >> 16) == (min >> 16) && (device >> 16) == (built >> 16) &&
	       min <= device && min <= built;
}

int aster_pkg_decode(const aster_pkg_policy_t *policy, const uint8_t *img, size_t size,
                     aster_manifest_t *m, const uint8_t **wasm, size_t *wasm_len,
                     const uint8_t **aot, size_t *aot_len, uint32_t *aot_target)
{
	if (!policy || !policy->target_id || !policy->alloc || !policy->release ||
	    !img || !m)
		return ASTER_EINVAL;
	if (size < ASTER_PKG_HDRSIZE) {
		return ASTER_ECORRUPT;
	}
	if (memcmp(img, ASTER_PKG_MAGIC, 4) != 0) {
		return ASTER_ECORRUPT;
	}
	uint16_t hdr_size = aster_le16(img + 6);
	if (aster_le16(img + 4) != 1 ||
	    (hdr_size != ASTER_PKG_HDRSIZE && hdr_size != ASTER_PKG_HDRSIZE_ASSETS) ||
	    size < hdr_size) {
		return ASTER_ECORRUPT;
	}

	uint32_t mo = aster_le32(img + 12), ml = aster_le32(img + 16);
	uint32_t wo = aster_le32(img + 20), wl = aster_le32(img + 24);
	uint32_t ao = aster_le32(img + 28), al = aster_le32(img + 32);
	uint32_t at = aster_le32(img + 36);
	uint32_t io = aster_le32(img + 40), il = aster_le32(img + 44);
	/* Bytes 56..63 are reserved: they held the ABI 1.5 ui.bin (UIB1) section
	 * offset/length, dropped in ABI 3.0 together with the widget runtime.
	 * Packages must write zeros; anything else is ignored, not rejected. */
	uint32_t aso = 0, asl = 0;

	if (hdr_size >= ASTER_PKG_HDRSIZE_ASSETS) {
		aso = aster_le32(img + 64);
		asl = aster_le32(img + 68);
	}

	if (!aster_pkg_in_bounds(mo, ml, size, hdr_size) || !ml || ml > 65536 || memchr(img + mo, 0, ml)) {
		return ASTER_ECORRUPT;
	}
	if (!aster_pkg_in_bounds(wo, wl, size, hdr_size) || wl < 8) {
		return ASTER_ECORRUPT;
	}
	/* wasm magic "\0asm" */
	if (memcmp(img + wo, "\0asm", 4) != 0) {
		return ASTER_ECORRUPT;
	}
	if (al) {
		if (!aster_pkg_in_bounds(ao, al, size, hdr_size) || al < 4) {
			return ASTER_ECORRUPT;
		}
		if (memcmp(img + ao, "\0aot", 4) != 0) {
			return ASTER_ECORRUPT;
		}
	}
	if (il && !aster_pkg_in_bounds(io, il, size, hdr_size)) {
		return ASTER_ECORRUPT;
	}
	if (asl) {
		if (!aster_pkg_in_bounds(aso, asl, size, hdr_size) || asl < 16) {
			return ASTER_ECORRUPT;
		}
		if (memcmp(img + aso, "ASTR", 4) != 0) {
			return ASTER_ECORRUPT;
		}
	}

	/* manifest copy (NUL-terminated) */
	char *jbuf = policy->alloc(ml + 1);
	if (!jbuf) {
		return ASTER_ENOMEM;
	}
	memcpy(jbuf, img + mo, ml);
	jbuf[ml] = 0;

	memset(m, 0, sizeof(*m));
	/* 0 is ASTER_ORIENT_PORTRAIT, so the zeroing above is NOT a valid default
	 * here: it would turn every package that never mentioned an orientation
	 * into one that asked for portrait. */
	m->orientation = ASTER_ORIENT_ANY;
	/* IDs are literal ASCII. Never truncate an overlong package name to
	 * another installed application's storage or handoff identity. */
	if (!aster_pkg_read_id(jbuf, m->id)) {
		policy->release(jbuf);
		return ASTER_ECORRUPT;
	}
	aster_json_str(jbuf, "name", m->name, sizeof(m->name));
	aster_pkg_read_description(jbuf, m->description);
	aster_json_str(jbuf, "version", m->version, sizeof(m->version));

	char abi[64];
	if (aster_json_obj(jbuf, "abi", abi, sizeof(abi)) == 0) {
		aster_json_str(abi, "min", m->abi_min, sizeof(m->abi_min));
		aster_json_str(abi, "target", m->abi_target, sizeof(m->abi_target));
	}

	char mem[128];
	if (aster_json_obj(jbuf, "memory", mem, sizeof(mem)) == 0) {
		uint32_t v;
		if (aster_json_u32(mem, "initial", &v) == 0)
			m->mem_initial = v;
		if (aster_json_u32(mem, "max", &v) == 0)
			m->mem_max = v;
		if (aster_json_u32(mem, "stack", &v) == 0)
			m->mem_stack = v;
		if (aster_json_u32(mem, "heap", &v) == 0)
			m->mem_heap = v;
	}

	int required = aster_pkg_read_requires(jbuf, m->requires);
	int boards = aster_pkg_read_boards(jbuf, m->supported_boards);
	if (required < 0 || boards < 0) {
		policy->release(jbuf);
		return ASTER_ECORRUPT;
	}
	m->requires_n = (uint32_t)required;
	m->supported_boards_n = (uint32_t)boards;
	m->optional_n = aster_json_str_array(jbuf, "optional", m->optional, 8);
	int permissions = aster_pkg_read_permissions(jbuf, m->permissions);
	if (permissions < 0 || aster_pkg_read_handlers(jbuf, aster_perm_mask(m->permissions, permissions),
	                                             &m->handlers)) {
		policy->release(jbuf);
		return ASTER_ECORRUPT;
	}
	m->permissions_n = (uint32_t)permissions;
	{
		char cat[16];

		if (aster_json_str(jbuf, "category", cat, sizeof(cat)) >= 0) {
			aster_pkg_norm_category(cat, m->category, sizeof(m->category));
		}
	}
	{
		char orient[16];

		if (aster_json_str(jbuf, "orientation", orient, sizeof(orient)) >= 0) {
			m->orientation = aster_pkg_norm_orientation(orient);
			if (m->orientation == ASTER_ORIENT_ANY) {
				/* Drop the key rather than guess a default: a
				 * package that asked to be pinned and misspelled
				 * it must not quietly get the other orientation,
				 * and this is the only moment anyone can be told
				 * which package it was. */
				report(policy, false,
				       "manifest: orientation '%s' is not "
				       "portrait/landscape; ignored, app follows "
				       "the panel",
				       orient);
			}
		}
	}

	/* Aster package identity is mandatory, including interpreter-only packages. */
	char product[16] = {0}, target_id[64] = {0};
	aster_json_str(jbuf, "product", product, sizeof(product));
	aster_json_str(jbuf, "target_id", target_id, sizeof(target_id));
	if (strcmp(product, "aster") != 0 || strcmp(target_id, policy->target_id) != 0) {
		report(policy, true, "package product/target mismatch: %s/%s", product, target_id);
		policy->release(jbuf);
		return ASTER_EABI;
	}
	policy->release(jbuf);

	if (!aster_pkg_abi_allowed(policy->abi_version, m->abi_min, m->abi_target)) {
		report(policy, true, "abi mismatch: rebuild with matching SDK (min %s, target %s)",
		       m->abi_min, m->abi_target);
		return ASTER_EABI;
	}

	if (wasm) {
		*wasm = img + wo;
	}
	if (wasm_len) {
		*wasm_len = wl;
	}
	if (aot) {
		*aot = al ? img + ao : NULL;
	}
	if (aot_len) {
		*aot_len = al;
	}
	if (aot_target) {
		*aot_target = at;
	}
	if (m) {
		m->has_icon = il != 0;
		m->icon_off = io;
		m->icon_len = il;
		m->icon_w = aster_le16(img + 52);
		m->icon_h = aster_le16(img + 54);
		m->hdr_size = hdr_size;
		m->assets_off = aso;
		m->assets_len = asl;
	}
	return ASTER_OK;
}

int8_t aster_pkg_norm_orientation(const char *src)
{
	if (!src || !src[0]) {
		return ASTER_ORIENT_ANY;
	}
	if (strcmp(src, "portrait") == 0) {
		return (int8_t)ASTER_ORIENT_PORTRAIT;
	}
	if (strcmp(src, "landscape") == 0) {
		return (int8_t)ASTER_ORIENT_LANDSCAPE;
	}
	return ASTER_ORIENT_ANY;
}

const char *aster_pkg_orientation_name(int8_t o)
{
	/* The two spellings are shared with aster_pkg_norm_orientation above and
	 * with sdk/tools/{build,verify_mja}.py. A third state ("any") has no
	 * spelling on purpose: see ASTER_ORIENT_ANY in the header. */
	switch (o) {
	case (int8_t)ASTER_ORIENT_PORTRAIT:
		return "portrait";
	case (int8_t)ASTER_ORIENT_LANDSCAPE:
		return "landscape";
	default:
		return NULL;
	}
}

void aster_pkg_norm_category(const char *src, char *dst, size_t n)
{
	if (!dst || n == 0) {
		return;
	}
	dst[0] = 0;
	if (!src || !src[0]) {
		return;
	}
	if (strcmp(src, "game") != 0 && strcmp(src, "tool") != 0 && strcmp(src, "system") != 0) {
		return;
	}
	strncpy(dst, src, n - 1);
	dst[n - 1] = 0;
}

/* ---- minimal JSON helpers ---- */

static const char *find_key(const char *json, const char *key)
{
	/* Only object members at depth one are visible. In particular, metadata,
	 * string contents and nested objects cannot supply permission fields.
	 * A duplicated requested key returns an invalid value instead of granting
	 * the first or the last occurrence. */
	const char *value = NULL;
	size_t length = strlen(key);
	const char *p = json + strspn(json, " \t\r\n");
	if (*p++ != '{')
		return "";
	unsigned depth = 1;
	while (*p && depth) {
		char c = *p++;
		if (c == '{' || c == '[') {
			depth++;
		} else if (c == '}' || c == ']') {
			depth--;
		} else if (c == '"') {
			const char *name = p;
			while (*p && *p != '"') {
				if (*p == '\\' && p[1])
					p++;
				p++;
			}
			if (!*p)
				return "";
			size_t n = (size_t)(p++ - name);
			if (depth != 1)
				continue;
			p += strspn(p, " \t\r\n");
			if (*p != ':')
				continue;
			if (memchr(name, '\\', n))
				return ""; /* Escape sequences are not used in Aster field names. */
			if (n == length && !memcmp(name, key, n)) {
				if (value)
					return "";
				value = p + 1;
			}
		}
	}
	return depth || p[strspn(p, " \t\r\n")] ? "" : value;
}

bool aster_pkg_read_id(const char *json, char id[64])
{
	const char *s = json ? find_key(json, "id") : NULL;
	if (!s || !id)
		return false;
	s += strspn(s, " \t\r\n");
	if (*s++ != '"')
		return false;
	size_t len = strcspn(s, "\"\\");
	if (!len || len >= 64 || s[len] != '"')
		return false;
	const char *end = s + len + 1;
	end += strspn(end, " \t\r\n");
	if (*end != ',' && *end != '}')
		return false;
	memcpy(id, s, len);
	id[len] = 0;
	return aster_pkg_id_valid(id);
}

int aster_json_str(const char *json, const char *key, char *out, size_t n)
{
	const char *v = find_key(json, key);
	if (!v) {
		return -1;
	}
	while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r') {
		v++;
	}
	if (*v != '"') {
		return -1;
	}
	v++;
	size_t i = 0;
	while (*v && *v != '"' && i + 1 < n) {
		if (*v == '\\' && v[1]) {
			v++;
		}
		out[i++] = *v++;
	}
	out[i] = 0;
	return (int)i;
}

/* Old packages have no introduction. Own the text and never leave a
 * partial UTF-8 character when a third-party package exceeds the limit. */
void aster_pkg_read_description(const char *json, char *out)
{
	out[0] = 0;
	if (aster_json_str(json, "description", out, ASTER_APP_DESCRIPTION_MAX) < 0) {
		return;
	}
	size_t len = strlen(out);
	if (!len)
		return;
	size_t start = len - 1;
	while (start && ((unsigned char)out[start] & 0xc0) == 0x80)
		start--;
	unsigned char c = (unsigned char)out[start];
	size_t width = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
	if (len - start < width)
		out[start] = 0;
}

int aster_json_u32(const char *json, const char *key, uint32_t *out)
{
	const char *v = find_key(json, key);
	if (!v) {
		return -1;
	}
	while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r') {
		v++;
	}
	char *end;
	unsigned long x = strtoul(v, &end, 10);
	if (end == v) {
		return -1;
	}
	*out = (uint32_t)x;
	return 0;
}

int aster_json_obj(const char *json, const char *key, char *out, size_t n)
{
	const char *v = find_key(json, key);
	if (!v) {
		return -1;
	}
	while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r') {
		v++;
	}
	if (*v != '{') {
		return -1;
	}
	const char *end = strchr(v, '}');
	if (!end) {
		return -1;
	}
	size_t len = (size_t)(end - v + 1);
	if (len >= n) {
		len = n - 1;
	}
	memcpy(out, v, len);
	out[len] = 0;
	return 0;
}

int aster_json_str_array(const char *json, const char *key, char arr[][24], int max)
{
	const char *v = find_key(json, key);
	if (!v) {
		return 0;
	}
	while (*v && *v != '[') {
		v++;
	}
	if (*v != '[') {
		return 0;
	}
	v++;
	int n = 0;
	while (*v && *v != ']' && n < max) {
		while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r' || *v == ',') {
			v++;
		}
		if (*v == ']') {
			break;
		}
		if (*v != '"') {
			v++;
			continue;
		}
		v++;
		int i = 0;
		while (*v && *v != '"' && i < 23) {
			arr[n][i++] = *v++;
		}
		arr[n][i] = 0;
		if (*v == '"') {
			v++;
		}
		n++;
	}
	return n;
}

/* The package stores up to eight capability names. Refuse an invalid or
 * oversized list before normalizing it to disk so no mandatory entry is lost. */
static int read_id_list(const char *json, const char *key, char *names, size_t stride, int limit)
{
	const char *p = find_key(json, key);
	if (!p)
		return 0;
	p += strspn(p, " \t\r\n");
	if (*p++ != '[')
		return -1;
	p += strspn(p, " \t\r\n");
	if (*p == ']')
		return 0;
	int count = 0;
	for (;;) {
		if (count == limit || *p++ != '"')
			return -1;
		size_t length = strspn(p, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-");
		if (!length || length >= stride || p[length] != '"')
			return -1;
		memcpy(names, p, length);
		names[length] = '\0';
		names += stride;
		count++;
		p += length + 1;
		p += strspn(p, " \t\r\n");
		if (*p == ']')
			return count;
		if (*p++ != ',')
			return -1;
		p += strspn(p, " \t\r\n");
	}
}

int aster_pkg_read_requires(const char *json, char names[8][24])
{
	return read_id_list(json, "requires", (char *)names, sizeof(names[0]), 8);
}

int aster_pkg_read_permissions(const char *json, char names[ASTER_MAX_PERMISSIONS][24])
{
	int count = read_id_list(json, "permissions", (char *)names, sizeof(names[0]), ASTER_MAX_PERMISSIONS);
	uint32_t seen = 0;
	for (int i = 0; i < count; i++) {
		uint32_t bit = aster_perm_bit(names[i]);
		if (!bit || (seen & bit))
			return -1;
		seen |= bit;
	}
	return count;
}

int aster_pkg_read_handlers(const char *json, uint32_t permissions, aster_pkg_handlers_t *out)
{
	memset(out, 0, sizeof(*out));
	int n = read_id_list(json, "file_types", (char *)out->file_types, sizeof(out->file_types[0]), 8);
	const uint32_t file_bits = ASTER_PERM_FS | ASTER_PERM_SD;
	if (n < 0 || (n && (permissions & file_bits) != file_bits))
		return ASTER_ECORRUPT;
	for (int i = 0; i < n; i++) {
		const char *ext = out->file_types[i];
		if (ext[strspn(ext, "abcdefghijklmnopqrstuvwxyz0123456789")])
			return ASTER_ECORRUPT;
		for (int j = 0; j < i; j++)
			if (!strcmp(ext, out->file_types[j]))
				return ASTER_ECORRUPT;
	}
	out->count = (uint8_t)n;
	const char *p = find_key(json, "input_method");
	if (!p)
		return ASTER_OK;
	p += strspn(p, " \t\r\n");
	if (!strncmp(p, "true", 4) && (permissions & ASTER_PERM_IME)) {
		out->input_method = true;
		p += 4;
	} else if (!strncmp(p, "false", 5)) {
		p += 5;
	} else {
		return ASTER_ECORRUPT;
	}
	p += strspn(p, " \t\r\n");
	return *p == ',' || *p == '}' ? ASTER_OK : ASTER_ECORRUPT;
}

int aster_pkg_read_boards(const char *json, char boards[8][40])
{
	return read_id_list(json, "supported_boards", (char *)boards, sizeof(boards[0]), 8);
}

bool aster_pkg_board_allowed(char boards[][40], int count, const char *board_id)
{
	if (count == 0)
		return true;
	if (count < 0 || count > 8 || !board_id)
		return false;
	for (int i = 0; i < count; i++)
		if (!strcmp(board_id, boards[i]))
			return true;
	return false;
}

static const char *const feature_names[] = {
	[ASTER_FEATURE_MEDIA_PLAYER] = "media-player",
	[ASTER_FEATURE_GRAPHICS_ACCEL] = "graphics-accel",
	[ASTER_FEATURE_CLI] = "cli",
	[ASTER_FEATURE_DISPLAY] = "display",
	[ASTER_FEATURE_TOUCH] = "touch",
	[ASTER_FEATURE_MOUSE] = "mouse",
	[ASTER_FEATURE_KEYBOARD] = "keyboard",
	[ASTER_FEATURE_CAMERA] = "camera",
	[ASTER_FEATURE_AUDIO_INPUT] = "audio-in",
	[ASTER_FEATURE_AUDIO_OUTPUT] = "audio-out",
	[ASTER_FEATURE_WIFI] = "wifi",
	[ASTER_FEATURE_NETWORK] = "network",
	[ASTER_FEATURE_HTTP] = "http",
	[ASTER_FEATURE_MQTT] = "mqtt",
	[ASTER_FEATURE_WEBSOCKET] = "websocket",
	[ASTER_FEATURE_TLS] = "tls",
	[ASTER_FEATURE_AUDIO_STREAM] = "audio-stream",
	[ASTER_FEATURE_AUDIO_EFFECTS] = "audio-effects",
	[ASTER_FEATURE_AUDIO_EFFECTS_MEMORY] = "audio-effects-memory",
	[ASTER_FEATURE_BLUETOOTH] = "bluetooth",
	[ASTER_FEATURE_ACCELEROMETER] = "accelerometer",
	[ASTER_FEATURE_GYROSCOPE] = "gyroscope",
	[ASTER_FEATURE_FILESYSTEM] = "filesystem",
	[ASTER_FEATURE_RTC] = "rtc",
	[ASTER_FEATURE_PSRAM] = "psram",
	[ASTER_FEATURE_FRAMEBUFFER] = "framebuffer",
};

#define UNKNOWN_REQUIREMENT (UINT64_C(1) << 63)
_Static_assert(sizeof(feature_names) / sizeof(feature_names[0]) <= 63,
               "reserve one bit for unknown requirements");

uint64_t aster_pkg_required_mask(char names[][24], int count)
{
	uint64_t mask = 0;
	if (count < 0 || count > 8)
		return UNKNOWN_REQUIREMENT;
	for (int i = 0; i < count; i++) {
		const char *name = !strcmp(names[i], "storage.app") ? "filesystem" : names[i];
		uint64_t bit = UNKNOWN_REQUIREMENT;
		for (size_t j = 0; j < sizeof(feature_names) / sizeof(feature_names[0]); j++) {
			if (feature_names[j] && !strcmp(name, feature_names[j])) {
				bit = UINT64_C(1) << j;
				break;
			}
		}
		mask |= bit;
	}
	return mask;
}

const char *aster_pkg_missing_requirement(uint64_t mask, bool (*available)(uint32_t))
{
	if (mask & UNKNOWN_REQUIREMENT)
		return "unknown capability";
	for (size_t i = 0; i < sizeof(feature_names) / sizeof(feature_names[0]); i++) {
		if ((mask & (UINT64_C(1) << i)) && !available(i))
			return feature_names[i];
	}
	return NULL;
}
