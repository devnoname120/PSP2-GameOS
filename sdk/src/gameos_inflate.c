/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Minimal zero-dependency RFC 1950/1951 zlib inflater for GameOS SDK.
 *
 * Copyright (C) 2026 shoui520
 *
 * Used by sdk/src/gameos_install.c to decompress FSELF seg0 of taihen.skprx
 * without requiring ScePaf or an external -lz link dependency.
 */

#include "gameos_inflate.h"

#include <string.h>

enum {
	INF_OK              =  0,
	INF_ERR_HEADER      = -1,
	INF_ERR_DATA        = -2,
	INF_ERR_OVERFLOW    = -3,
	INF_ERR_CHECKSUM    = -4,

	MAX_BITS            = 15,
	MAX_LCODES          = 286,
	MAX_DCODES          = 30,
	MAX_FIX_LCODES      = 288,
	MAX_CODES           = MAX_LCODES + MAX_DCODES,
	ADLER_MOD           = 65521u,
};

typedef struct BitStream {
	const uint8_t *in;
	size_t         in_len;
	size_t         in_pos;
	uint32_t       bit_buf;
	int            bit_cnt;

	uint8_t       *out;
	size_t         out_cap;
	size_t         out_pos;
} BitStream;

typedef struct HuffTree {
	uint16_t count[MAX_BITS + 1];
	uint16_t sym[MAX_FIX_LCODES];
} HuffTree;

static int bs_need_bits(BitStream *bs, int n)
{
	while (bs->bit_cnt < n) {
		if (bs->in_pos >= bs->in_len)
			return INF_ERR_DATA;
		bs->bit_buf |= (uint32_t)bs->in[bs->in_pos++] << bs->bit_cnt;
		bs->bit_cnt += 8;
	}
	return INF_OK;
}

static int bs_read_bits(BitStream *bs, int n, uint32_t *out_val)
{
	if (n == 0) {
		*out_val = 0;
		return INF_OK;
	}

	if (bs_need_bits(bs, n) != INF_OK)
		return INF_ERR_DATA;

	*out_val     = bs->bit_buf & ((1u << n) - 1u);
	bs->bit_buf >>= n;
	bs->bit_cnt  -= n;
	return INF_OK;
}

static int huff_build(HuffTree *tree, const uint8_t *lengths, int num_syms)
{
	uint16_t offs[MAX_BITS + 1];

	memset(tree->count, 0, sizeof(tree->count));
	for (int i = 0; i < num_syms; i++) {
		if (lengths[i] > MAX_BITS)
			return INF_ERR_DATA;
		tree->count[lengths[i]]++;
	}

	if (tree->count[0] == (uint16_t)num_syms)
		return INF_OK;

	/* Verify Kraft inequality (check for oversubscribed tree) */
	int left = 1;
	for (int bits = 1; bits <= MAX_BITS; bits++) {
		left <<= 1;
		left -= tree->count[bits];
		if (left < 0)
			return INF_ERR_DATA;
	}

	offs[1] = 0;
	for (int bits = 1; bits < MAX_BITS; bits++)
		offs[bits + 1] = (uint16_t)(offs[bits] + tree->count[bits]);

	for (int sym = 0; sym < num_syms; sym++) {
		if (lengths[sym] != 0)
			tree->sym[offs[lengths[sym]]++] = (uint16_t)sym;
	}

	return INF_OK;
}

static int huff_decode(BitStream *bs, const HuffTree *tree, int *out_sym)
{
	int code  = 0;
	int first = 0;
	int index = 0;

	for (int len = 1; len <= MAX_BITS; len++) {
		uint32_t bit = 0;
		if (bs_read_bits(bs, 1, &bit) != INF_OK)
			return INF_ERR_DATA;

		code |= (int)bit;
		int count = tree->count[len];
		if (code - count < first) {
			*out_sym = tree->sym[index + (code - first)];
			return INF_OK;
		}
		index += count;
		first += count;
		first <<= 1;
		code  <<= 1;
	}

	return INF_ERR_DATA;
}

static int inflate_stored_block(BitStream *bs)
{
	/* Discard padding bits to align on byte boundary */
	bs->bit_buf = 0;
	bs->bit_cnt = 0;

	if (bs->in_pos + 4 > bs->in_len)
		return INF_ERR_DATA;

	uint16_t len  = (uint16_t)(bs->in[bs->in_pos]     | ((uint16_t)bs->in[bs->in_pos + 1] << 8));
	uint16_t nlen = (uint16_t)(bs->in[bs->in_pos + 2] | ((uint16_t)bs->in[bs->in_pos + 3] << 8));
	bs->in_pos += 4;

	if ((uint16_t)(len ^ nlen) != 0xFFFFu)
		return INF_ERR_DATA;
	if (bs->in_pos + len > bs->in_len)
		return INF_ERR_DATA;
	if (bs->out_pos + len > bs->out_cap)
		return INF_ERR_OVERFLOW;

	memcpy(bs->out + bs->out_pos, bs->in + bs->in_pos, len);
	bs->in_pos  += len;
	bs->out_pos += len;
	return INF_OK;
}

static int inflate_huffman_block(
	BitStream *bs,
	const HuffTree *lit_tree,
	const HuffTree *dist_tree)
{
	static const uint16_t k_len_base[29] = {
		3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
		35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258,
	};
	static const uint8_t k_len_extra[29] = {
		0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
		3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0,
	};
	static const uint16_t k_dist_base[30] = {
		1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
		257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
		8193, 12289, 16385, 24577,
	};
	static const uint8_t k_dist_extra[30] = {
		0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
		7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13,
	};

	for (;;) {
		int sym = 0;
		if (huff_decode(bs, lit_tree, &sym) != INF_OK)
			return INF_ERR_DATA;

		if (sym < 256) {
			if (bs->out_pos >= bs->out_cap)
				return INF_ERR_OVERFLOW;
			bs->out[bs->out_pos++] = (uint8_t)sym;
			continue;
		}

		if (sym == 256)
			return INF_OK;

		int len_idx = sym - 257;
		if (len_idx < 0 || len_idx >= 29)
			return INF_ERR_DATA;

		uint32_t extra = 0;
		if (bs_read_bits(bs, k_len_extra[len_idx], &extra) != INF_OK)
			return INF_ERR_DATA;
		size_t match_len = (size_t)k_len_base[len_idx] + (size_t)extra;

		int dist_idx = 0;
		if (huff_decode(bs, dist_tree, &dist_idx) != INF_OK)
			return INF_ERR_DATA;
		if (dist_idx < 0 || dist_idx >= 30)
			return INF_ERR_DATA;

		if (bs_read_bits(bs, k_dist_extra[dist_idx], &extra) != INF_OK)
			return INF_ERR_DATA;
		size_t dist = (size_t)k_dist_base[dist_idx] + (size_t)extra;

		if (dist == 0 || dist > bs->out_pos)
			return INF_ERR_DATA;
		if (bs->out_pos + match_len > bs->out_cap)
			return INF_ERR_OVERFLOW;

		/* Byte-wise copy handles overlapping RLE matches (dist < match_len) */
		for (size_t i = 0; i < match_len; i++) {
			bs->out[bs->out_pos] = bs->out[bs->out_pos - dist];
			bs->out_pos++;
		}
	}
}

static int inflate_fixed_block(BitStream *bs)
{
	uint8_t  lit_lens[MAX_FIX_LCODES];
	uint8_t  dist_lens[MAX_DCODES];
	HuffTree lit_tree;
	HuffTree dist_tree;

	int i = 0;
	for (; i < 144; i++) lit_lens[i] = 8;
	for (; i < 256; i++) lit_lens[i] = 9;
	for (; i < 280; i++) lit_lens[i] = 7;
	for (; i < 288; i++) lit_lens[i] = 8;
	for (i = 0; i < MAX_DCODES; i++) dist_lens[i] = 5;

	if (huff_build(&lit_tree, lit_lens, MAX_FIX_LCODES) != INF_OK ||
	    huff_build(&dist_tree, dist_lens, MAX_DCODES)   != INF_OK)
		return INF_ERR_DATA;

	return inflate_huffman_block(bs, &lit_tree, &dist_tree);
}

static int inflate_dynamic_block(BitStream *bs)
{
	static const uint8_t k_order[19] = {
		16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15,
	};

	uint32_t hlit = 0, hdist = 0, hclen = 0;
	if (bs_read_bits(bs, 5, &hlit)  != INF_OK ||
	    bs_read_bits(bs, 5, &hdist) != INF_OK ||
	    bs_read_bits(bs, 4, &hclen) != INF_OK)
		return INF_ERR_DATA;

	int nlen  = (int)hlit  + 257;
	int ndist = (int)hdist + 1;
	int ncode = (int)hclen + 4;
	if (nlen > MAX_LCODES || ndist > MAX_DCODES)
		return INF_ERR_DATA;

	uint8_t code_lens[19];
	memset(code_lens, 0, sizeof(code_lens));
	for (int i = 0; i < ncode; i++) {
		uint32_t v = 0;
		if (bs_read_bits(bs, 3, &v) != INF_OK)
			return INF_ERR_DATA;
		code_lens[k_order[i]] = (uint8_t)v;
	}

	HuffTree code_tree;
	if (huff_build(&code_tree, code_lens, 19) != INF_OK)
		return INF_ERR_DATA;

	uint8_t lengths[MAX_CODES];
	int     idx   = 0;
	int     total = nlen + ndist;

	while (idx < total) {
		int sym = 0;
		if (huff_decode(bs, &code_tree, &sym) != INF_OK)
			return INF_ERR_DATA;

		if (sym < 16) {
			lengths[idx++] = (uint8_t)sym;
			continue;
		}

		uint8_t  val = 0;
		uint32_t rep = 0;
		if (sym == 16) {
			if (idx == 0 || bs_read_bits(bs, 2, &rep) != INF_OK)
				return INF_ERR_DATA;
			val = lengths[idx - 1];
			rep += 3;
		} else if (sym == 17) {
			if (bs_read_bits(bs, 3, &rep) != INF_OK)
				return INF_ERR_DATA;
			rep += 3;
		} else if (sym == 18) {
			if (bs_read_bits(bs, 7, &rep) != INF_OK)
				return INF_ERR_DATA;
			rep += 11;
		} else {
			return INF_ERR_DATA;
		}

		if (idx + (int)rep > total)
			return INF_ERR_DATA;

		for (uint32_t k = 0; k < rep; k++)
			lengths[idx++] = val;
	}

	if (lengths[256] == 0)
		return INF_ERR_DATA;

	HuffTree lit_tree;
	HuffTree dist_tree;
	if (huff_build(&lit_tree,  lengths,        nlen)  != INF_OK ||
	    huff_build(&dist_tree, lengths + nlen, ndist) != INF_OK)
		return INF_ERR_DATA;

	return inflate_huffman_block(bs, &lit_tree, &dist_tree);
}

static uint32_t compute_adler32(const uint8_t *buf, size_t len)
{
	uint32_t s1 = 1u;
	uint32_t s2 = 0u;

	for (size_t i = 0; i < len; i++) {
		s1 = (s1 + buf[i]) % ADLER_MOD;
		s2 = (s2 + s1)     % ADLER_MOD;
	}

	return (s2 << 16) | s1;
}

int32_t gameos_zlib_inflate(
	uint8_t *dst,
	size_t dst_cap,
	const uint8_t *src,
	size_t src_len)
{
	if (!dst || !src || src_len < 6u)
		return INF_ERR_HEADER;

	uint8_t cmf = src[0];
	uint8_t flg = src[1];

	/* Method must be Deflate (8), window <= 32 KiB, no preset dict, header mod 31 == 0 */
	if ((cmf & 0x0Fu) != 8u || (cmf >> 4) > 7u ||
	    (flg & 0x20u) != 0u || (((uint16_t)cmf << 8) | flg) % 31u != 0u)
		return INF_ERR_HEADER;

	BitStream bs;
	memset(&bs, 0, sizeof(bs));
	bs.in      = src + 2;
	bs.in_len  = src_len - 6;	/* exclude 2-byte header and 4-byte trailing Adler-32 */
	bs.out     = dst;
	bs.out_cap = dst_cap;

	uint32_t bfinal = 0;
	do {
		uint32_t btype = 0;
		if (bs_read_bits(&bs, 1, &bfinal) != INF_OK ||
		    bs_read_bits(&bs, 2, &btype)  != INF_OK)
			return INF_ERR_DATA;

		int ret = INF_ERR_DATA;
		if (btype == 0u)
			ret = inflate_stored_block(&bs);
		else if (btype == 1u)
			ret = inflate_fixed_block(&bs);
		else if (btype == 2u)
			ret = inflate_dynamic_block(&bs);

		if (ret != INF_OK)
			return ret;
	} while (!bfinal);

	/* Verify big-endian Adler-32 trailer */
	const uint8_t *t        = src + (src_len - 4);
	uint32_t       expected = ((uint32_t)t[0] << 24) | ((uint32_t)t[1] << 16) |
	                          ((uint32_t)t[2] << 8)  |  (uint32_t)t[3];
	if (compute_adler32(dst, bs.out_pos) != expected)
		return INF_ERR_CHECKSUM;

	return (int32_t)bs.out_pos;
}
