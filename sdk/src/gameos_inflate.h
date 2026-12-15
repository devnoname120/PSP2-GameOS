/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Minimal zero-dependency RFC 1950/1951 zlib inflater for GameOS SDK.
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Inflates a zlib-wrapped (RFC 1950) deflate stream into dst[0..dst_cap).
 * Verifies the zlib header and trailing Adler-32 checksum.
 *
 * Returns exact decompressed byte count (>= 0) on success, or negative on error.
 */
int32_t gameos_zlib_inflate(
	uint8_t *dst,
	size_t dst_cap,
	const uint8_t *src,
	size_t src_len);
