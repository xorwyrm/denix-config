/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <linux/types.h>

struct pe_image {
	u64 load_base;
	u64 entry_va;
	u64 image_size;
	u64 pref_base;
};

int pe_probe(const void *blob, unsigned long blob_size, u64 *image_size_out);
int pe_load(const void *blob, unsigned long blob_size, u64 dst_va, struct pe_image *out);
u64 pe_find_export(u64 img_base, u64 img_size, const char *name);
int pe_resolve_imports(u64 img_base, u64 img_size, u64 exp_base, u64 exp_size,
		       unsigned int *resolved_out, const char **missing_out);
int pe_resolve_imports2(u64 img_base, u64 img_size,
			u64 exp1_base, u64 exp1_size,
			u64 exp2_base, u64 exp2_size,
			unsigned int *resolved_out, const char **missing_out);
