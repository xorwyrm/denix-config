// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal PE32+ (x86_64) loader, relocator, and import/export binder for nt.ko.
 */
#include "pe_loader.h"
#include <linux/errno.h>
#include <linux/string.h>

#define PE_DOS_MAGIC        0x5A4D
#define PE_NT_SIG           0x00004550U
#define PE_MACHINE_AMD64    0x8664
#define PE_OPT_MAGIC_PE32P  0x020B

#define PE_DIR_EXPORT       0
#define PE_DIR_IMPORT       1
#define PE_DIR_BASERELOC    5

#define PE_REL_ABSOLUTE     0
#define PE_REL_HIGHLOW      3
#define PE_REL_DIR64        10

struct pe_dos_hdr {
	u16 e_magic;
	u8  pad[58];
	u32 e_lfanew;
} __packed;

struct pe_file_hdr {
	u16 machine;
	u16 num_sections;
	u32 timestamp;
	u32 symtab_ptr;
	u32 num_syms;
	u16 opt_hdr_size;
	u16 characteristics;
} __packed;

struct pe_data_dir {
	u32 rva;
	u32 size;
} __packed;

struct pe_opt_hdr64 {
	u16 magic;
	u8  maj_link, min_link;
	u32 size_code, size_init, size_uninit;
	u32 entry_rva;
	u32 base_code;
	u64 image_base;
	u32 sec_align, file_align;
	u16 maj_os, min_os, maj_img, min_img, maj_sub, min_sub;
	u32 win32_ver;
	u32 size_image;
	u32 size_headers;
	u32 checksum;
	u16 subsystem, dll_chars;
	u64 stack_res, stack_com, heap_res, heap_com;
	u32 loader_flags;
	u32 num_rva_sizes;
	struct pe_data_dir dirs[16];
} __packed;

struct pe_sec_hdr {
	char name[8];
	u32  virt_size;
	u32  virt_addr;
	u32  raw_size;
	u32  raw_ptr;
	u32  reloc_ptr;
	u32  lineno_ptr;
	u16  num_relocs;
	u16  num_linenos;
	u32  characteristics;
} __packed;

struct pe_reloc_block {
	u32 page_rva;
	u32 block_size;
} __packed;

struct pe_export_dir {
	u32 characteristics;
	u32 timestamp;
	u16 maj_ver, min_ver;
	u32 name_rva;
	u32 ordinal_base;
	u32 num_functions;
	u32 num_names;
	u32 addr_functions_rva;
	u32 addr_names_rva;
	u32 addr_ordinals_rva;
} __packed;

struct pe_import_desc {
	u32 orig_first_thunk;
	u32 timestamp;
	u32 forwarder_chain;
	u32 name_rva;
	u32 first_thunk;
} __packed;

static int pe_parse_headers(const u8 *b, unsigned long sz,
			    const struct pe_file_hdr **fh_out,
			    const struct pe_opt_hdr64 **oh_out,
			    const struct pe_sec_hdr **sh_out)
{
	const struct pe_dos_hdr *dos;
	const struct pe_file_hdr *fh;
	const struct pe_opt_hdr64 *oh;
	u32 lfanew;

	if (sz < sizeof(*dos))
		return -EINVAL;
	dos = (const struct pe_dos_hdr *)b;
	if (dos->e_magic != PE_DOS_MAGIC)
		return -EINVAL;
	lfanew = dos->e_lfanew;
	if (lfanew + 4 + sizeof(*fh) + sizeof(*oh) > sz)
		return -EINVAL;
	if (*(const u32 *)(b + lfanew) != PE_NT_SIG)
		return -EINVAL;
	fh = (const struct pe_file_hdr *)(b + lfanew + 4);
	if (fh->machine != PE_MACHINE_AMD64 || fh->opt_hdr_size < sizeof(*oh))
		return -EINVAL;
	oh = (const struct pe_opt_hdr64 *)(b + lfanew + 4 + sizeof(*fh));
	if (oh->magic != PE_OPT_MAGIC_PE32P)
		return -EINVAL;
	if (lfanew + 4 + sizeof(*fh) + fh->opt_hdr_size +
	    (unsigned long)fh->num_sections * sizeof(struct pe_sec_hdr) > sz)
		return -EINVAL;

	*fh_out = fh;
	*oh_out = oh;
	*sh_out = (const struct pe_sec_hdr *)(b + lfanew + 4 + sizeof(*fh) + fh->opt_hdr_size);
	return 0;
}

int pe_probe(const void *blob, unsigned long blob_size, u64 *image_size_out)
{
	const struct pe_file_hdr *fh;
	const struct pe_opt_hdr64 *oh;
	const struct pe_sec_hdr *sh;
	int err = pe_parse_headers(blob, blob_size, &fh, &oh, &sh);

	if (err)
		return err;
	if (image_size_out)
		*image_size_out = oh->size_image;
	return 0;
}

static int pe_apply_relocs(u64 dst_va, u64 img_size, const struct pe_opt_hdr64 *oh)
{
	s64 delta = (s64)(dst_va - oh->image_base);
	u32 dir_rva, dir_sz, off = 0;

	if (delta == 0 || oh->num_rva_sizes <= PE_DIR_BASERELOC)
		return 0;
	dir_rva = oh->dirs[PE_DIR_BASERELOC].rva;
	dir_sz = oh->dirs[PE_DIR_BASERELOC].size;
	if (!dir_rva || !dir_sz)
		return 0;
	if ((u64)dir_rva + dir_sz > img_size)
		return -EINVAL;

	while (off + sizeof(struct pe_reloc_block) <= dir_sz) {
		const struct pe_reloc_block *blk = (const struct pe_reloc_block *)(dst_va + dir_rva + off);
		const u16 *entries;
		u32 count, i;

		if (blk->block_size < sizeof(*blk) || off + blk->block_size > dir_sz)
			break;
		entries = (const u16 *)(blk + 1);
		count = (blk->block_size - sizeof(*blk)) / sizeof(u16);
		for (i = 0; i < count; i++) {
			u16 type = entries[i] >> 12;
			u32 rva = blk->page_rva + (entries[i] & 0xfff);

			if (type == PE_REL_ABSOLUTE)
				continue;
			if (type == PE_REL_DIR64) {
				if ((u64)rva + 8 > img_size)
					return -EINVAL;
				*(u64 *)(dst_va + rva) += (u64)delta;
			} else if (type == PE_REL_HIGHLOW) {
				if ((u64)rva + 4 > img_size)
					return -EINVAL;
				*(u32 *)(dst_va + rva) += (u32)delta;
			} else {
				return -EOPNOTSUPP;
			}
		}
		off += blk->block_size;
	}
	return 0;
}

int pe_load(const void *blob, unsigned long blob_size, u64 dst_va, struct pe_image *out)
{
	const u8 *b = blob;
	const struct pe_file_hdr *fh;
	const struct pe_opt_hdr64 *oh;
	const struct pe_sec_hdr *sh;
	u16 i;
	int err;

	err = pe_parse_headers(b, blob_size, &fh, &oh, &sh);
	if (err)
		return err;
	if (oh->size_headers > blob_size || oh->size_headers > oh->size_image)
		return -EINVAL;

	memset((void *)dst_va, 0, oh->size_image);
	memcpy((void *)dst_va, b, oh->size_headers);

	for (i = 0; i < fh->num_sections; i++) {
		u32 raw_sz = sh[i].raw_size;
		u32 raw_ptr = sh[i].raw_ptr;
		u32 va = sh[i].virt_addr;
		u32 copy_sz = raw_sz;

		if (!raw_sz)
			continue;
		if (sh[i].virt_size && copy_sz > sh[i].virt_size)
			copy_sz = sh[i].virt_size;
		if ((u64)raw_ptr + copy_sz > blob_size || (u64)va + copy_sz > oh->size_image)
			return -EINVAL;
		memcpy((void *)(dst_va + va), b + raw_ptr, copy_sz);
	}

	err = pe_apply_relocs(dst_va, oh->size_image, oh);
	if (err)
		return err;

	out->load_base = dst_va;
	out->entry_va = oh->entry_rva ? dst_va + oh->entry_rva : 0;
	out->image_size = oh->size_image;
	out->pref_base = oh->image_base;
	return 0;
}

u64 pe_find_export(u64 img_base, u64 img_size, const char *name)
{
	const struct pe_file_hdr *fh;
	const struct pe_opt_hdr64 *oh;
	const struct pe_sec_hdr *sh;
	const struct pe_export_dir *ed;
	const u32 *names, *funcs;
	const u16 *ords;
	u32 i;

	if (pe_parse_headers((const u8 *)img_base, img_size, &fh, &oh, &sh))
		return 0;
	if (oh->num_rva_sizes <= PE_DIR_EXPORT || !oh->dirs[PE_DIR_EXPORT].rva)
		return 0;
	if ((u64)oh->dirs[PE_DIR_EXPORT].rva + sizeof(*ed) > img_size)
		return 0;
	ed = (const struct pe_export_dir *)(img_base + oh->dirs[PE_DIR_EXPORT].rva);
	if ((u64)ed->addr_names_rva + (u64)ed->num_names * 4 > img_size ||
	    (u64)ed->addr_ordinals_rva + (u64)ed->num_names * 2 > img_size ||
	    (u64)ed->addr_functions_rva + (u64)ed->num_functions * 4 > img_size)
		return 0;

	names = (const u32 *)(img_base + ed->addr_names_rva);
	ords = (const u16 *)(img_base + ed->addr_ordinals_rva);
	funcs = (const u32 *)(img_base + ed->addr_functions_rva);

	for (i = 0; i < ed->num_names; i++) {
		const char *ename;
		u16 ord;

		if (names[i] >= img_size)
			continue;
		ename = (const char *)(img_base + names[i]);
		if (strcmp(ename, name) == 0) {
			ord = ords[i];
			if (ord >= ed->num_functions)
				return 0;
			return img_base + funcs[ord];
		}
	}
	return 0;
}

int pe_resolve_imports2(u64 img_base, u64 img_size,
			u64 exp1_base, u64 exp1_size,
			u64 exp2_base, u64 exp2_size,
			unsigned int *resolved_out, const char **missing_out)
{
	const struct pe_file_hdr *fh;
	const struct pe_opt_hdr64 *oh;
	const struct pe_sec_hdr *sh;
	const struct pe_import_desc *imp;
	unsigned int resolved = 0;

	if (missing_out)
		*missing_out = NULL;
	if (resolved_out)
		*resolved_out = 0;
	if (pe_parse_headers((const u8 *)img_base, img_size, &fh, &oh, &sh))
		return -EINVAL;
	if (oh->num_rva_sizes <= PE_DIR_IMPORT || !oh->dirs[PE_DIR_IMPORT].rva)
		return 0;

	imp = (const struct pe_import_desc *)(img_base + oh->dirs[PE_DIR_IMPORT].rva);
	for (; imp->name_rva || imp->first_thunk; imp++) {
		u32 ilt_rva = imp->orig_first_thunk ? imp->orig_first_thunk : imp->first_thunk;
		const u64 *ilt;
		u64 *iat;
		unsigned int idx;

		if (!ilt_rva || !imp->first_thunk ||
		    ilt_rva >= img_size || imp->first_thunk >= img_size)
			return -EINVAL;
		ilt = (const u64 *)(img_base + ilt_rva);
		iat = (u64 *)(img_base + imp->first_thunk);

		for (idx = 0; ilt[idx] != 0; idx++) {
			const char *sym;
			u64 target = 0;

			if (ilt[idx] & (1ULL << 63))
				return -EOPNOTSUPP;
			if ((ilt[idx] + 2) >= img_size)
				return -EINVAL;
			sym = (const char *)(img_base + ilt[idx] + 2);
			if (exp1_base && exp1_size)
				target = pe_find_export(exp1_base, exp1_size, sym);
			if (!target && exp2_base && exp2_size)
				target = pe_find_export(exp2_base, exp2_size, sym);
			if (!target) {
				if (missing_out)
					*missing_out = sym;
				return -ENOENT;
			}
			iat[idx] = target;
			resolved++;
		}
	}

	if (resolved_out)
		*resolved_out = resolved;
	return 0;
}

int pe_resolve_imports(u64 img_base, u64 img_size, u64 exp_base, u64 exp_size,
		       unsigned int *resolved_out, const char **missing_out)
{
	return pe_resolve_imports2(img_base, img_size, exp_base, exp_size, 0, 0,
				   resolved_out, missing_out);
}
