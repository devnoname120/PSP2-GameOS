/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Shared taiHEN config.txt detection, backup, and *KERNEL editing helpers.
 *
 * Copyright (C) 2026 shoui520
 *
 * Header-only, freestanding C (zero libc allocation or stdio dependencies) so
 * both the -nostdlib PAF GameOS Manager and the standard VitaSDK GameOS SDK
 * share identical, unit-tested taiHEN config handling.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifndef GAMEOS_TAIHEN_HOST_TEST
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#endif

#define GAMEOS_TAIHEN_UX0_DIR		"ux0:tai"
#define GAMEOS_TAIHEN_UX0_CFG		"ux0:tai/config.txt"
#define GAMEOS_TAIHEN_UR0_DIR		"ur0:tai"
#define GAMEOS_TAIHEN_UR0_CFG		"ur0:tai/config.txt"
#define GAMEOS_TAIHEN_LOADER_ENTRY	"ur0:tai/gameos_loader.skprx"
#define GAMEOS_TAIHEN_LOADER_NAME	"gameos_loader.skprx"

enum {
	GAMEOS_TAIHEN_CFG_MAX_BYTES = 64 * 1024,
	GAMEOS_TAIHEN_BACKUP_MAX    = 9,

	GAMEOS_TAIHEN_OK            =  0,
	GAMEOS_TAIHEN_ERR_ARG       = -1,
	GAMEOS_TAIHEN_ERR_TOO_LARGE = -2,
	GAMEOS_TAIHEN_ERR_NO_SPACE  = -3,
	GAMEOS_TAIHEN_ERR_IO        = -4,
	GAMEOS_TAIHEN_ERR_BACKUP    = -5,
	GAMEOS_TAIHEN_ERR_EACCES    = -6,
};

typedef struct GameosTaihenParseResult {
	int    has_kernel_section;
	int    has_loader_entry;
	int    uses_crlf;
	size_t insert_offset;		/* byte offset in original buffer where entry should be inserted */
	int    needs_leading_eol;	/* 1 if byte before insert_offset is not '\n' */
	char   loader_entry_path[96];
} GameosTaihenParseResult;

typedef struct GameosTaihenConfigState {
	int  exists;
	int  uses_ux0;
	int  has_kernel_section;
	int  has_loader_entry;
	int  loader_file_exists;
	char config_path[64];
	char dir_path[32];
	char sync_dev[8];
	char loader_entry_path[96];
} GameosTaihenConfigState;

static inline char gtai_tolower(char c)
{
	return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static inline size_t gtai_strlen(const char *s)
{
	size_t n = 0;
	while (s && s[n] != '\0')
		n++;
	return n;
}

static inline void gtai_copy_str(char *dst, size_t dst_sz, const char *src)
{
	if (!dst || dst_sz == 0)
		return;

	size_t i = 0;
	if (src) {
		while (src[i] != '\0' && i + 1 < dst_sz) {
			dst[i] = src[i];
			i++;
		}
	}
	dst[i] = '\0';
}

static inline void gtai_memcpy(void *dst, const void *src, size_t len)
{
	uint8_t       *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (size_t i = 0; i < len; i++)
		d[i] = s[i];
}

static inline int gtai_is_space(char c)
{
	return (c == ' ' || c == '\t');
}

/* Case-insensitive substring check within a bounded line slice [start, end) */
static inline int gtai_slice_contains_ci(
	const char *start,
	const char *end,
	const char *needle)
{
	size_t nlen = gtai_strlen(needle);
	if (!start || !end || nlen == 0 || (size_t)(end - start) < nlen)
		return 0;

	const char *limit = end - nlen;
	for (const char *p = start; p <= limit; p++) {
		size_t j = 0;
		while (j < nlen && gtai_tolower(p[j]) == gtai_tolower(needle[j]))
			j++;
		if (j == nlen)
			return 1;
	}

	return 0;
}

/* Matches exact section header name (e.g. "*KERNEL") followed by EOL, whitespace, or '#' */
static inline int gtai_is_section_name(
	const char *p,
	const char *end,
	const char *sec_name)
{
	size_t slen = gtai_strlen(sec_name);
	if ((size_t)(end - p) < slen)
		return 0;

	for (size_t i = 0; i < slen; i++) {
		if (p[i] != sec_name[i])
			return 0;
	}

	if (p + slen == end)
		return 1;

	char next = p[slen];
	return gtai_is_space(next) || next == '#';
}

/*
 * Parses a taiHEN config.txt buffer line-by-line:
 *   - Handles UTF-8 BOM on line 0, CRLF and LF line endings, and '#' comments.
 *   - Detects whether an uncommented gameos_loader.skprx entry already exists
 *     under *KERNEL.
 *   - Computes insert_offset at the end of the *KERNEL section (right after
 *     the last non-blank entry/comment in *KERNEL and before the next *SECTION
 *     header) so existing storage/system drivers at the top of *KERNEL keep
 *     their load order.
 */
static inline void gameos_taihen_parse_config(
	const char *buf,
	size_t len,
	GameosTaihenParseResult *out)
{
	out->has_kernel_section   = 0;
	out->has_loader_entry     = 0;
	out->uses_crlf            = 0;
	out->insert_offset        = len;
	out->needs_leading_eol    = (len > 0 && buf[len - 1] != '\n') ? 1 : 0;
	out->loader_entry_path[0] = '\0';

	if (!buf || len == 0)
		return;

	size_t crlf_count = 0;
	size_t lf_count   = 0;
	size_t pos        = 0;
	int    in_kernel  = 0;
	size_t kernel_last_content_end = 0;
	int    kernel_last_had_nl      = 1;

	/* Skip UTF-8 BOM on line 0 when matching headers (BOM bytes are preserved in output) */
	if (len >= 3 &&
	    (uint8_t)buf[0] == 0xEFu &&
	    (uint8_t)buf[1] == 0xBBu &&
	    (uint8_t)buf[2] == 0xBFu)
		pos = 3;

	while (pos < len) {
		size_t line_start = pos;
		size_t line_end   = pos;
		while (line_end < len && buf[line_end] != '\n')
			line_end++;

		int    has_nl       = (line_end < len && buf[line_end] == '\n') ? 1 : 0;
		size_t next_pos     = has_nl ? (line_end + 1) : line_end;
		size_t content_end  = line_end;

		if (content_end > line_start && buf[content_end - 1] == '\r') {
			content_end--;
			if (has_nl)
				crlf_count++;
		} else if (has_nl) {
			lf_count++;
		}

		/* Trim leading horizontal whitespace */
		const char *p = buf + line_start;
		const char *e = buf + content_end;
		while (p < e && gtai_is_space(*p))
			p++;

		if (p < e && *p == '*') {
			/* Section header: e.g. *KERNEL, *main, *ALL, *TITLEID */
			if (gtai_is_section_name(p, e, "*KERNEL")) {
				out->has_kernel_section = 1;
				in_kernel               = 1;
				kernel_last_content_end = next_pos;
				kernel_last_had_nl      = has_nl;
			} else {
				in_kernel = 0;
			}
		} else if (in_kernel) {
			if (p < e) {
				/* Advance insertion point past non-blank lines inside *KERNEL */
				kernel_last_content_end = next_pos;
				kernel_last_had_nl      = has_nl;

				if (*p != '#') {
					/* Strip trailing inline comment and trailing spaces before matching */
					const char *code_end = p;
					while (code_end < e && *code_end != '#')
						code_end++;
					while (code_end > p && gtai_is_space(code_end[-1]))
						code_end--;
					if (gtai_slice_contains_ci(p, code_end, GAMEOS_TAIHEN_LOADER_NAME)) {
						out->has_loader_entry = 1;
						size_t plen = (size_t)(code_end - p);
						if (plen >= sizeof(out->loader_entry_path))
							plen = sizeof(out->loader_entry_path) - 1u;
						gtai_memcpy(out->loader_entry_path, p, plen);
						out->loader_entry_path[plen] = '\0';
					}
				}
			}
		}

		pos = next_pos;
	}

	out->uses_crlf = (crlf_count > lf_count) ? 1 : 0;

	if (out->has_kernel_section) {
		out->insert_offset     = kernel_last_content_end;
		out->needs_leading_eol = kernel_last_had_nl ? 0 : 1;
	} else {
		out->insert_offset     = len;
		out->needs_leading_eol = (len > 0 && buf[len - 1] != '\n') ? 1 : 0;
	}
}

/*
 * Produces the updated config.txt contents into out_buf without modifying
 * src_buf. Preserves existing bytes, BOM, comments, and CRLF/LF endings.
 *
 * Returns GAMEOS_TAIHEN_OK and sets *out_len on success.
 */
static inline int gameos_taihen_build_edited_config(
	const char *src_buf,
	size_t src_len,
	char *out_buf,
	size_t out_cap,
	size_t *out_len)
{
	if (!out_buf || !out_len || (src_len > 0 && !src_buf))
		return GAMEOS_TAIHEN_ERR_ARG;

	GameosTaihenParseResult pr;
	gameos_taihen_parse_config(src_buf, src_len, &pr);

	const char *eol     = pr.uses_crlf ? "\r\n" : "\n";
	size_t      eol_len = pr.uses_crlf ? 2u : 1u;

	if (pr.has_loader_entry) {
		if (src_len > out_cap)
			return GAMEOS_TAIHEN_ERR_NO_SPACE;
		if (src_len > 0)
			gtai_memcpy(out_buf, src_buf, src_len);
		*out_len = src_len;
		return GAMEOS_TAIHEN_OK;
	}

	const char *entry     = GAMEOS_TAIHEN_LOADER_ENTRY;
	size_t      entry_len = gtai_strlen(entry);

	char   ins[96];
	size_t ins_len = 0;

	if (pr.needs_leading_eol) {
		gtai_memcpy(ins + ins_len, eol, eol_len);
		ins_len += eol_len;
	}

	if (!pr.has_kernel_section) {
		static const char k_hdr[] = "*KERNEL";
		if (src_len > 0) {
			gtai_memcpy(ins + ins_len, eol, eol_len);
			ins_len += eol_len;
		}
		gtai_memcpy(ins + ins_len, k_hdr, sizeof(k_hdr) - 1u);
		ins_len += sizeof(k_hdr) - 1u;
		gtai_memcpy(ins + ins_len, eol, eol_len);
		ins_len += eol_len;
	}

	gtai_memcpy(ins + ins_len, entry, entry_len);
	ins_len += entry_len;
	gtai_memcpy(ins + ins_len, eol, eol_len);
	ins_len += eol_len;

	if (src_len + ins_len > out_cap)
		return GAMEOS_TAIHEN_ERR_NO_SPACE;

	size_t head_len = pr.insert_offset;
	size_t tail_len = src_len - head_len;

	if (head_len > 0)
		gtai_memcpy(out_buf, src_buf, head_len);
	gtai_memcpy(out_buf + head_len, ins, ins_len);
	if (tail_len > 0)
		gtai_memcpy(out_buf + head_len + ins_len, src_buf + head_len, tail_len);

	*out_len = src_len + ins_len;
	return GAMEOS_TAIHEN_OK;
}

/* Formats "<dir>/config.txt.gameos_bak" (index 1) or "..._bak2" .. "..._bak9" */
static inline void gameos_taihen_format_backup_path(
	const char *dir_path,
	int index,
	char *out_path,
	size_t out_sz)
{
	static const char suffix[] = "/config.txt.gameos_bak";
	size_t dlen = gtai_strlen(dir_path);
	size_t slen = sizeof(suffix) - 1u;
	size_t need = dlen + slen + ((index > 1) ? 1u : 0u) + 1u;

	if (!out_path || out_sz == 0)
		return;
	if (need > out_sz) {
		out_path[0] = '\0';
		return;
	}

	gtai_memcpy(out_path, dir_path, dlen);
	gtai_memcpy(out_path + dlen, suffix, slen);
	size_t p = dlen + slen;
	if (index > 1 && index <= GAMEOS_TAIHEN_BACKUP_MAX)
		out_path[p++] = (char)('0' + index);
	out_path[p] = '\0';
}

#ifndef GAMEOS_TAIHEN_HOST_TEST

#define GTAI_SCE_EACCES ((int)0x8001000Du)

static inline int gtai_file_exists(const char *path, size_t *out_size, int *out_eacces)
{
	SceIoStat st;
	int ret = sceIoGetstat(path, &st);
	if (ret < 0) {
		if (ret == GTAI_SCE_EACCES && out_eacces)
			*out_eacces = 1;
		return 0;
	}

	if (SCE_S_ISDIR(st.st_mode))
		return 0;

	if (out_size)
		*out_size = (st.st_size > 0) ? (size_t)st.st_size : 0u;
	return 1;
}

static inline int gtai_read_file_exact(const char *path, char *buf, size_t size)
{
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return (fd == GTAI_SCE_EACCES) ? GAMEOS_TAIHEN_ERR_EACCES : GAMEOS_TAIHEN_ERR_IO;

	size_t done = 0;
	while (done < size) {
		int r = sceIoRead(fd, buf + done, size - done);
		if (r <= 0) {
			sceIoClose(fd);
			return GAMEOS_TAIHEN_ERR_IO;
		}
		done += (size_t)r;
	}

	sceIoClose(fd);
	return GAMEOS_TAIHEN_OK;
}

static inline int gtai_write_file_exact(
	const char *path,
	const char *sync_dev,
	const char *buf,
	size_t size)
{
	SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd < 0)
		return (fd == GTAI_SCE_EACCES) ? GAMEOS_TAIHEN_ERR_EACCES : GAMEOS_TAIHEN_ERR_IO;

	size_t done = 0;
	while (done < size) {
		int w = sceIoWrite(fd, buf + done, size - done);
		if (w <= 0) {
			sceIoClose(fd);
			return GAMEOS_TAIHEN_ERR_IO;
		}
		done += (size_t)w;
	}

	sceIoClose(fd);
	sceIoSync(sync_dev, 0);
	return GAMEOS_TAIHEN_OK;
}

/*
 * Detects which taiHEN config.txt is active on this Vita:
 *   - taiHEN prioritizes ux0:tai/config.txt whenever present;
 *   - if ux0:tai/ is absent or has no config.txt, ur0:tai/config.txt is active.
 *
 * Caller provides scratch_buf of at least GAMEOS_TAIHEN_CFG_MAX_BYTES bytes.
 */
static inline int gameos_taihen_inspect_active(
	GameosTaihenConfigState *out,
	char *scratch_buf,
	size_t scratch_sz)
{
	if (!out || !scratch_buf || scratch_sz == 0)
		return GAMEOS_TAIHEN_ERR_ARG;

	out->exists               = 0;
	out->uses_ux0             = 0;
	out->has_kernel_section   = 0;
	out->has_loader_entry     = 0;
	out->loader_file_exists   = 0;
	out->config_path[0]       = '\0';
	out->dir_path[0]          = '\0';
	out->sync_dev[0]          = '\0';
	out->loader_entry_path[0] = '\0';

	int    eacces  = 0;
	size_t cfg_sz  = 0;

	if (gtai_file_exists(GAMEOS_TAIHEN_UX0_CFG, &cfg_sz, &eacces)) {
		out->exists   = 1;
		out->uses_ux0 = 1;
		gtai_copy_str(out->config_path, sizeof(out->config_path), GAMEOS_TAIHEN_UX0_CFG);
		gtai_copy_str(out->dir_path,    sizeof(out->dir_path),    GAMEOS_TAIHEN_UX0_DIR);
		gtai_copy_str(out->sync_dev,    sizeof(out->sync_dev),    "ux0:");
	} else if (gtai_file_exists(GAMEOS_TAIHEN_UR0_CFG, &cfg_sz, &eacces)) {
		out->exists   = 1;
		out->uses_ux0 = 0;
		gtai_copy_str(out->config_path, sizeof(out->config_path), GAMEOS_TAIHEN_UR0_CFG);
		gtai_copy_str(out->dir_path,    sizeof(out->dir_path),    GAMEOS_TAIHEN_UR0_DIR);
		gtai_copy_str(out->sync_dev,    sizeof(out->sync_dev),    "ur0:");
	} else {
		if (eacces)
			return GAMEOS_TAIHEN_ERR_EACCES;
		out->exists   = 0;
		out->uses_ux0 = 0;
		gtai_copy_str(out->config_path, sizeof(out->config_path), GAMEOS_TAIHEN_UR0_CFG);
		gtai_copy_str(out->dir_path,    sizeof(out->dir_path),    GAMEOS_TAIHEN_UR0_DIR);
		gtai_copy_str(out->sync_dev,    sizeof(out->sync_dev),    "ur0:");
		return GAMEOS_TAIHEN_OK;
	}

	if (cfg_sz > scratch_sz)
		return GAMEOS_TAIHEN_ERR_TOO_LARGE;

	if (cfg_sz == 0)
		return GAMEOS_TAIHEN_OK;

	int r = gtai_read_file_exact(out->config_path, scratch_buf, cfg_sz);
	if (r != GAMEOS_TAIHEN_OK)
		return r;

	GameosTaihenParseResult pr;
	gameos_taihen_parse_config(scratch_buf, cfg_sz, &pr);
	out->has_kernel_section = pr.has_kernel_section;
	out->has_loader_entry   = pr.has_loader_entry;
	gtai_copy_str(out->loader_entry_path, sizeof(out->loader_entry_path), pr.loader_entry_path);
	if (pr.has_loader_entry && pr.loader_entry_path[0] != '\0') {
		size_t skprx_sz = 0;
		out->loader_file_exists =
			(gtai_file_exists(pr.loader_entry_path, &skprx_sz, NULL) && skprx_sz > 0) ? 1 : 0;
	}
	return GAMEOS_TAIHEN_OK;
}

/*
 * Backs up the user's active taiHEN config.txt inside their taiHEN directory
 * (never clobbering an existing original backup), then adds
 * ur0:tai/gameos_loader.skprx under *KERNEL.
 *
 * Caller provides src_buf (>= GAMEOS_TAIHEN_CFG_MAX_BYTES) and
 * dst_buf (>= GAMEOS_TAIHEN_CFG_MAX_BYTES + 128).
 *
 * Sets *out_already = 1 if already present (no files written).
 */
static inline int gameos_taihen_apply_loader_edit(
	char *src_buf,
	size_t src_cap,
	char *dst_buf,
	size_t dst_cap,
	GameosTaihenConfigState *out_state,
	char *out_bak_path,
	size_t out_bak_sz,
	int *out_already)
{
	if (!src_buf || !dst_buf || !out_state)
		return GAMEOS_TAIHEN_ERR_ARG;

	if (out_bak_path && out_bak_sz > 0)
		out_bak_path[0] = '\0';
	if (out_already)
		*out_already = 0;

	int ret = gameos_taihen_inspect_active(out_state, src_buf, src_cap);
	if (ret != GAMEOS_TAIHEN_OK)
		return ret;

	if (out_state->has_loader_entry) {
		if (out_already)
			*out_already = 1;
		return GAMEOS_TAIHEN_OK;
	}

	size_t src_len = 0;
	if (out_state->exists) {
		if (!gtai_file_exists(out_state->config_path, &src_len, NULL))
			return GAMEOS_TAIHEN_ERR_IO;
		if (src_len > src_cap)
			return GAMEOS_TAIHEN_ERR_TOO_LARGE;
		if (src_len > 0) {
			ret = gtai_read_file_exact(out_state->config_path, src_buf, src_len);
			if (ret != GAMEOS_TAIHEN_OK)
				return ret;
		}

		/* Pick first unused backup name so the original untouched config is preserved */
		char bak_path[96];
		bak_path[0] = '\0';
		for (int idx = 1; idx <= GAMEOS_TAIHEN_BACKUP_MAX; idx++) {
			gameos_taihen_format_backup_path(out_state->dir_path, idx, bak_path, sizeof(bak_path));
			if (!gtai_file_exists(bak_path, NULL, NULL))
				break;
			if (idx == GAMEOS_TAIHEN_BACKUP_MAX) {
				/* Keep _bak (original) untouched; overwrite _bak9 as rolling latest */
				break;
			}
		}

		if (bak_path[0] == '\0')
			return GAMEOS_TAIHEN_ERR_BACKUP;

		/* Write and verify backup BEFORE touching config.txt */
		ret = gtai_write_file_exact(bak_path, out_state->sync_dev, src_buf, src_len);
		if (ret != GAMEOS_TAIHEN_OK)
			return (ret == GAMEOS_TAIHEN_ERR_EACCES) ? ret : GAMEOS_TAIHEN_ERR_BACKUP;

		size_t bak_sz = 0;
		if (!gtai_file_exists(bak_path, &bak_sz, NULL) || bak_sz != src_len)
			return GAMEOS_TAIHEN_ERR_BACKUP;

		if (out_bak_path && out_bak_sz > 0)
			gtai_copy_str(out_bak_path, out_bak_sz, bak_path);
	} else {
		sceIoMkdir(out_state->dir_path, 0777);
	}

	size_t dst_len = 0;
	ret = gameos_taihen_build_edited_config(src_buf, src_len, dst_buf, dst_cap, &dst_len);
	if (ret != GAMEOS_TAIHEN_OK)
		return ret;

	ret = gtai_write_file_exact(out_state->config_path, out_state->sync_dev, dst_buf, dst_len);
	if (ret != GAMEOS_TAIHEN_OK) {
		/* Best-effort restore from original buffer if config.txt write failed partway */
		if (out_state->exists && src_len > 0)
			gtai_write_file_exact(out_state->config_path, out_state->sync_dev, src_buf, src_len);
		return ret;
	}

	out_state->exists             = 1;
	out_state->has_kernel_section = 1;
	out_state->has_loader_entry   = 1;
	gtai_copy_str(out_state->loader_entry_path, sizeof(out_state->loader_entry_path),
	              GAMEOS_TAIHEN_LOADER_ENTRY);
	{
		size_t skprx_sz = 0;
		out_state->loader_file_exists =
			(gtai_file_exists(GAMEOS_TAIHEN_LOADER_ENTRY, &skprx_sz, NULL) && skprx_sz > 0) ? 1 : 0;
	}
	return GAMEOS_TAIHEN_OK;
}

#endif /* !GAMEOS_TAIHEN_HOST_TEST */
