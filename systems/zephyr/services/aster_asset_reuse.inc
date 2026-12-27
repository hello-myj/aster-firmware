/* SPDX-License-Identifier: MIT
 * Private ARD1 serial input. Called under files_lock. This code reads only
 * a digest-named upload and the selected slot; it never writes a file.
 *
 * LE: magic, ASTP length, prefix length, file count, 64-bit literal mask,
 * SHA256(ASTP), board[40], SHA256 entries[32*n], original prefix through
 * ASTR names, padded literals in table order, original signature if present.
 */
enum { REUSE_HEADER = 96, REUSE_MAX = 32 * 1024 * 1024 };

struct reuse_work {
	aster_manifest_t target;
	char dir[128], previous[ASTER_MANIFEST_MAX];
	uint8_t hashes[64][32], expected[32];
};

static bool reuse_path(const char *s)
{
	/* Use a deliberately narrow FAT-safe subset. Reject hidden components,
	 * trailing dots, 8.3 aliases and separators other than a single slash. */
	if (!*s || strlen(s) >= 96 || strstr(s, ".."))
		return false;
	for (;;) {
		size_t n = strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-");
		if (!n || s[0] == '.' || s[n - 1] == '.')
			return false;
		if (!s[n])
			return true;
		if (s[n] != '/')
			return false;
		s += n + 1;
	}
}

static bool reuse_conflict(const char *a, const char *b)
{
	while (*a && *b) {
		unsigned x = (unsigned char)*a++, y = (unsigned char)*b++;
		if (x >= 'A' && x <= 'Z')
			x += 'a' - 'A';
		if (y >= 'A' && y <= 'Z')
			y += 'a' - 'A';
		if (x != y)
			return false;
	}
	return (!*a || *a == '/') && (!*b || *b == '/');
}

static size_t reuse_aligned(size_t n)
{
	return (n + 3u) & ~(size_t)3u; /* n is bounded by REUSE_MAX */
}

/* Prove the exact layout and length before opening a single asset. In
 * particular the ASTP parser can only inspect bytes in the supplied prefix. */
static bool reuse_layout(const uint8_t *img, size_t total, size_t prefix, unsigned count,
                         uint64_t literals, size_t stored)
{
	if (prefix < 72 || prefix > total || memcmp(img, "ASTP", 4) ||
	    aster_le16(img + 4) != 1 || aster_le16(img + 6) != 72)
		return false;
	uint32_t flags = aster_le32(img + 8);
	if (flags != 4 && flags != 5)
		return false;
	size_t cursor = 72, signature = flags & 1 ? 64 : 0;
	const unsigned offsets[] = {12, 20, 28, 40};
	for (unsigned i = 0; i < 4; i++) {
		unsigned off = aster_le32(img + offsets[i]), len = aster_le32(img + offsets[i] + 4);
		if (!len && i == 3 && !off)
			continue;
		if (!len || off != cursor || len > prefix - cursor)
			return false;
		cursor += reuse_aligned(len);
		if (cursor > prefix)
			return false;
	}
	size_t table = 16 + count * 12, length = aster_le32(img + 68);
	if (aster_le32(img + 64) != cursor || signature > total - cursor ||
	    length != total - cursor - signature || table > prefix - cursor)
		return false;
	const uint8_t *blob = img + cursor;
	size_t payload = prefix - cursor, data = payload, names = table, bytes = signature;
	if (memcmp(blob, "ASTR", 4) || aster_le16(blob + 4) != 1 || aster_le16(blob + 6) != count)
		return false;
	for (unsigned i = 0; i < count; i++) {
		const uint8_t *entry = blob + 16 + i * 12;
		size_t file = aster_le32(entry + 4), len = aster_le32(entry + 8);
		if (aster_le32(entry) != names || names >= payload ||
		    !memchr(blob + names, 0, payload - names) ||
		    file != data || data > length || len > length - data)
			return false;
		const char *name = (const char *)blob + names;
		if (!reuse_path(name))
			return false;
		for (unsigned j = 0; j < i; j++)
			if (reuse_conflict(name, (const char *)blob + aster_le32(blob + 16 + 12 * j)))
				return false;
		names += strlen(name) + 1;
		data += reuse_aligned(len);
		if (literals & (UINT64_C(1) << i))
			bytes += reuse_aligned(len);
	}
	return reuse_aligned(names) == payload && data == length && bytes == stored;
}

static bool reuse_read(const char *path, void *dst, size_t size)
{
	struct fs_dirent entry;
	struct fs_file_t f;
	if (fs_stat(path, &entry) || entry.type != FS_DIR_ENTRY_FILE || entry.size != size)
		return false;
	fs_file_t_init(&f);
	if (fs_open(&f, path, FS_O_READ))
		return false;
	int got = aster_fs_read_safe(&f, dst, size);
	return fs_close(&f) == 0 && got >= 0 && (size_t)got == size;
}

static int reuse_source(struct reuse_work *w)
{
	char base[128], path[160], id[64];
	struct aster_version active;
	int slot;
	if (!aster_app_mgr_code_slot(w->target.id, &slot) || (slot != 0 && slot != 1))
		return ASTER_ENOENT;
	aster_storage_app_dir(base, sizeof(base), w->target.id);
	if (aster_app_mgr_check_directory(base, w->target.id) != ASTER_OK)
		return ASTER_EPERM;
	if (aster_versions_prepare(base, &active) || active.slot != slot ||
	    aster_versions_dir(w->dir, sizeof(w->dir), base, slot))
		return ASTER_EIO;
	struct fs_dirent st;
	snprintf(path, sizeof(path), "%s/manifest.json", w->dir);
	if (fs_stat(path, &st) || !st.size || st.size >= sizeof(w->previous) ||
	    !reuse_read(path, w->previous, st.size))
		return ASTER_EIO;
	w->previous[st.size] = 0;
	if (!aster_pkg_read_id(w->previous, id) || strcmp(id, w->target.id))
		return ASTER_EPERM;
	int n = aster_pkg_read_boards(w->previous, w->target.supported_boards);
	if (n < 0 || !aster_pkg_board_allowed(w->target.supported_boards, n, CONFIG_ASTER_BOARD_ID))
		return ASTER_EPERM;
	return ASTER_OK;
}

static int reuse_expand(struct reuse_work *w, uint8_t *img, size_t total, size_t size,
                        const char *digest, uint64_t *missing)
{
	uint8_t *packet = img + (total - size);
	uint8_t hash[32];
	if (reuse_sha256(packet, size, hash))
		return ASTER_EIO;
	const char *hex = "0123456789abcdef";
	for (unsigned i = 0; i < sizeof(hash); i++)
		if (digest[2*i] != hex[hash[i] >> 4] || digest[2*i+1] != hex[hash[i] & 15])
			return ASTER_ECORRUPT;

	size_t prefix = aster_le32(packet + 8);
	unsigned n = aster_le32(packet + 12);
	uint64_t literals = aster_le32(packet + 16) | ((uint64_t)aster_le32(packet + 20) << 32);
	const char board[40] = CONFIG_ASTER_BOARD_ID;
	if (memcmp(packet + 56, board, sizeof(board)) || !n || n > 64 ||
	    (n < 64 && (literals >> n)))
		return ASTER_ECORRUPT;
	size_t meta = REUSE_HEADER + n * 32;
	if (meta > size || prefix > size - meta)
		return ASTER_ECORRUPT;
	memcpy(w->expected, packet + 24, 32);
	memcpy(w->hashes, packet + REUSE_HEADER, 32 * n);
	/* The uploaded bytes sit at the end of one full-size PSRAM allocation.
	 * Expanding forward never overwrites an unread literal or the signature. */
	uint8_t *next = packet + meta + prefix;
	memmove(img, packet + meta, prefix);
	if (!reuse_layout(img, total, prefix, n, literals, size - meta - prefix))
		return ASTER_ECORRUPT;
	aster_manifest_t *m = &w->target;
	uint32_t target;
	int err = aster_pkg_parse(img, total, m, NULL, NULL, NULL, NULL, &target);
	if (err)
		return err;
	if (!aster_pkg_id_valid(m->id) || target != CONFIG_ASTER_AOT_TARGET_ID ||
	    !aster_pkg_board_allowed(m->supported_boards, m->supported_boards_n, CONFIG_ASTER_BOARD_ID))
		return ASTER_EPERM;
	err = reuse_source(w);
	if (err == ASTER_ENOENT) {
		*missing = UINT64_MAX >> (64 - n);
		return ASTER_EAGAIN;
	}
	if (err)
		return err;
	uint8_t *blob = img + m->assets_off;
	uint64_t need = 0;
	for (unsigned i = 0; i < n; i++) {
		const uint8_t *entry = blob + 16 + i * 12;
		uint8_t *dest = blob + aster_le32(entry + 4);
		size_t len = aster_le32(entry + 8);
		uint64_t bit = UINT64_C(1) << i;
		if (literals & bit) {
			memmove(dest, next, reuse_aligned(len));
			next += reuse_aligned(len);
		} else {
			char path[256];
			const char *name = (const char *)blob + aster_le32(entry);
			if (snprintf(path, sizeof(path), "%s/assets/%s", w->dir, name) >= (int)sizeof(path))
				return ASTER_ECORRUPT;
			if (!reuse_read(path, dest, len)) {
				need |= bit;
				continue;
			}
			memset(dest + len, 0, reuse_aligned(len) - len);
		}
		if (reuse_sha256(dest, len, hash))
			return ASTER_EIO;
		if (memcmp(hash, w->hashes[i], 32)) {
			if (literals & bit)
				return ASTER_ECORRUPT;
			need |= bit;
		}
	}
	if (need) {
		*missing = need;
		return ASTER_EAGAIN;
	}
	if (reuse_sha256(img, total, hash))
		return ASTER_EIO;
	return memcmp(hash, w->expected, 32) ? ASTER_ECORRUPT : ASTER_OK;
}

static int reuse_load(const char *path, const char *digest, uint64_t *missing,
                      uint8_t **img, size_t *size)
{
	if (aster_app_mgr_is_live(NULL))
		return ASTER_EBUSY;
	struct fs_dirent st;
	if (fs_stat(path, &st) || st.type != FS_DIR_ENTRY_FILE ||
	    st.size < REUSE_HEADER || st.size >= REUSE_MAX)
		return ASTER_ECORRUPT;
	struct fs_file_t f;
	fs_file_t_init(&f);
	if (fs_open(&f, path, FS_O_READ))
		return ASTER_EIO;
	uint8_t header[8];
	int err = ASTER_ECORRUPT;
	uint8_t *data = NULL;
	if (aster_fs_read_safe(&f, header, sizeof(header)) == sizeof(header) &&
	    !memcmp(header, "ARD1", 4)) {
		*size = aster_le32(header + 4);
		if (*size > st.size && *size <= REUSE_MAX) {
			data = aster_psram_alloc(*size);
			if (data) {
				uint8_t *packet = data + (*size - st.size);
				memcpy(packet, header, sizeof(header));
				size_t left = st.size - sizeof(header);
				err = aster_fs_read_safe(&f, packet + sizeof(header), left) == (int)left
				          ? ASTER_OK : ASTER_EIO;
			} else {
				err = ASTER_ENOMEM;
			}
		}
	}
	if (fs_close(&f))
		err = ASTER_EIO;
	if (!err) {
		struct reuse_work *w = aster_psram_alloc(sizeof(*w));
		if (w) {
			err = reuse_expand(w, data, *size, st.size, digest, missing);
			aster_psram_free(w);
		} else {
			err = ASTER_ENOMEM;
		}
	}
	if (err) {
		if (data)
			aster_psram_free(data);
		return err;
	}
	*img = data;
	return ASTER_OK;
}
