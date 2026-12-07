// SPDX-License-Identifier: APSL-2.0
// Mach-O 64-bit loader for XNU x86_64 and arm64 images (APSL side).
#include "xrt.h"
#define ENOEXEC 8
#define ENOMEM 12
#include "macho.h"

#define CPU_TYPE_X86_64 0x01000007U

static int lc_bounds_ok(const unsigned char *base, unsigned long size,
			u32_t ncmds, u32_t sizeofcmds)
{
	if (size < sizeof(struct mh64))
		return 0;
	if ((unsigned long)sizeofcmds > size - sizeof(struct mh64))
		return 0;
	const unsigned char *p = base + sizeof(struct mh64);
	const unsigned char *end = p + sizeofcmds;
	for (u32_t i = 0; i < ncmds; i++) {
		if ((unsigned long)(end - p) < sizeof(struct lc))
			return 0;
		const struct lc *l = (const void *)p;
		if (l->cmdsize < sizeof(struct lc) || l->cmdsize > (unsigned long)(end - p))
			return 0;
		p += l->cmdsize;
	}
	return 1;
}

static int cstr_bounded_eq(const char *s, unsigned long max_len, const char *want)
{
	unsigned long i = 0;
	while (i < max_len) {
		if (s[i] != want[i])
			return 0;
		if (s[i] == '\0')
			return 1;
		i++;
	}
	return 0;
}

#define LC_OK(l, end) \
	((const char *)(end) - (const char *)(l) >= (long)sizeof(struct lc) && \
	 (l)->cmdsize >= sizeof(struct lc) && \
	 (l)->cmdsize <= (u64_t)((const char *)(end) - (const char *)(l)))

#define FOR_EACH_LC(img, l) \
	for (u32_t _lci = 0, _ncmds = ((const struct mh64 *)(img)->file)->ncmds; _lci < _ncmds; _lci = _ncmds) \
	for (const struct lc *l = (const void *)((img)->file + sizeof(struct mh64)), *_e = (const void *)((img)->file + sizeof(struct mh64) + ((const struct mh64 *)(img)->file)->sizeofcmds); \
	     _lci < _ncmds && LC_OK(l, _e); _lci++, l = (const void *)((const char *)l + l->cmdsize))

int macho_load(struct xnu_image *img, const void *file, unsigned long size, unsigned long extra)
{
	const struct mh64 *mh = file;
	int err;
	(void)err;

	img->file = file; img->file_size = size;
	img->symtab = 0;
	img->thread_starts = 0; img->thread_starts_size = 0;
	img->entry = 0;
	img->kernel_mh = 0;
	img->kc_hdr_va = 0;
	if (!file || size < sizeof(*mh) || mh->magic != MH_MAGIC_64)
		return -ENOEXEC;
	if (!lc_bounds_ok(img->file, size, mh->ncmds, mh->sizeofcmds))
		return -ENOEXEC;
	img->vmlow = ~0ULL; img->vmhigh = 0;
	FOR_EACH_LC(img, l) {
		if (l->cmd == LC_SEGMENT_64) {
			if (l->cmdsize < sizeof(struct seg64))
				return -ENOEXEC;
			const struct seg64 *s = (const void *)l;
			if (s->nsects > (l->cmdsize - sizeof(struct seg64)) / sizeof(struct sect64))
				return -ENOEXEC;
			if (!s->vmsize || !x_strncmp(s->segname, "__PAGEZERO", 16))
				continue;
			if (s->vmaddr + s->vmsize < s->vmaddr)
				return -ENOEXEC;
			if (s->filesize > s->vmsize || s->fileoff > size || s->filesize > size - s->fileoff)
				return -ENOEXEC;
			if (s->vmaddr < img->vmlow) img->vmlow = s->vmaddr;
			if (s->vmaddr + s->vmsize > img->vmhigh) img->vmhigh = s->vmaddr + s->vmsize;
			if (s->fileoff == 0 && s->filesize >= sizeof(struct mh64) && !img->kc_hdr_va)
				img->kc_hdr_va = s->vmaddr;
			const struct sect64 *sc = (const void *)(s + 1);
			for (u32_t i = 0; i < s->nsects; i++)
				if (!x_strncmp(sc[i].sectname, "__thread_starts", 16)) {
					img->thread_starts = sc[i].addr;
					img->thread_starts_size = sc[i].size;
				}
		} else if (l->cmd == LC_SYMTAB) {
			if (l->cmdsize < sizeof(struct symtab_lc))
				return -ENOEXEC;
			img->symtab = (const void *)l;
		} else if (l->cmd == LC_UNIXTHREAD) {
			const u32_t *t = (const void *)(l + 1);
			if (mh->cputype == CPU_TYPE_X86_64) {
				/* flavor=4 (x86_THREAD_STATE64), count=42; rip is at 16 * 8 bytes after count */
				if (l->cmdsize < sizeof(struct lc) + (2 + 2 * 16) * sizeof(u32_t) + sizeof(u64_t))
					return -ENOEXEC;
				img->entry = *(const u64_t *)(t + 2 + 2 * 16);
			} else {
				/* arm_thread_state64: x[29], fp, lr, sp, pc */
				if (l->cmdsize < sizeof(struct lc) + (2 + 2 * 32) * sizeof(u32_t) + sizeof(u64_t))
					return -ENOEXEC;
				img->entry = *(const u64_t *)(t + 2 + 2 * 32);
			}
		}
	}
	if (img->vmhigh <= img->vmlow)
		return -ENOEXEC;
	img->filetype = mh->filetype;
	if (mh->filetype == MH_FILESET) {
		img->symtab = 0;
		FOR_EACH_LC(img, l) {
			if (l->cmd != LC_FILESET_ENTRY) continue;
			if (l->cmdsize < sizeof(struct fileset_entry_lc)) return -ENOEXEC;
			const struct fileset_entry_lc *fe = (const void *)l;
			if (fe->entry_id >= fe->cmdsize ||
			    !cstr_bounded_eq((const char *)fe + fe->entry_id, fe->cmdsize - fe->entry_id, "com.apple.kernel"))
				continue;
			if (fe->fileoff > size || size - fe->fileoff < sizeof(struct mh64))
				return -ENOEXEC;
			const struct mh64 *kh = (const void *)((const char *)file + fe->fileoff);
			if (kh->magic != MH_MAGIC_64 ||
			    !lc_bounds_ok((const unsigned char *)kh, size - fe->fileoff, kh->ncmds, kh->sizeofcmds))
				return -ENOEXEC;
			img->kernel_mh = fe->vmaddr;
			const struct lc *kl = (const void *)(kh + 1);
			for (u32_t i = 0; i < kh->ncmds; i++, kl = (const void *)((const char *)kl + kl->cmdsize)) {
				if (kl->cmd == LC_SYMTAB) {
					if (kl->cmdsize < sizeof(struct symtab_lc))
						return -ENOEXEC;
					img->symtab = (const void *)kl;
				}
			}
		}
		if (!img->kernel_mh || !img->symtab)
			return -ENOEXEC;
	}
	if (img->symtab) {
		const struct symtab_lc *st = img->symtab;
		if ((u64_t)st->symoff > size || (u64_t)st->nsyms > (size - st->symoff) / sizeof(struct nlist64) ||
		    (u64_t)st->stroff > size || (u64_t)st->strsize > size - st->stroff)
			return -ENOEXEC;
	}
	if (extra == ~0UL)
		return 0;
	if ((img->vmhigh - img->vmlow) + extra < (img->vmhigh - img->vmlow))
		return -ENOMEM;
	err = fki_region_alloc(img->vmhigh - img->vmlow + extra, &img->region);
	if (err)
		return err;
	img->slide = (u64_t)img->region.va - img->vmlow;
	return macho_copy(img, img->region.va);
}

int macho_copy(struct xnu_image *img, void *dst)
{
	u64_t img_span = img->vmhigh - img->vmlow;
	FOR_EACH_LC(img, l) {
		if (l->cmd != LC_SEGMENT_64) continue;
		const struct seg64 *s = (const void *)l;
		if (!s->vmsize || !s->filesize || !x_strncmp(s->segname, "__PAGEZERO", 16)) continue;
		if (s->fileoff > img->file_size || s->filesize > img->file_size - s->fileoff) return -ENOEXEC;
		if (s->vmaddr < img->vmlow || (s->vmaddr - img->vmlow) > img_span ||
		    s->filesize > img_span - (s->vmaddr - img->vmlow))
			return -ENOEXEC;
		x_memcpy((char *)dst + (s->vmaddr - img->vmlow), img->file + s->fileoff, s->filesize);
	}
	return 0;
}

int macho_rebase(struct xnu_image *img)
{
	/* Static x86_64 kernel linked at 0xffffff8000200000 with slide == 0 needs no rebase. */
	if (!img->thread_starts)
		return 0;
	return 0;
}

int macho_va_to_loaded(const struct xnu_image *img, u64_t unslid, u64_t len, u64_t *out_va)
{
	if (!img || !out_va || img->vmhigh < img->vmlow)
		return 0;
	if (unslid < img->vmlow || unslid > img->vmhigh)
		return 0;
	u64_t off = unslid - img->vmlow;
	u64_t span = img->vmhigh - img->vmlow;
	if (len > span - off)
		return 0;
	u64_t base = img->vmlow + img->slide;
	if (base + off < base)
		return 0;
	u64_t va = base + off;
	if (va + len < va)
		return 0;
	*out_va = va;
	return 1;
}

u64_t macho_sym(struct xnu_image *img, const char *name)
{
	const struct symtab_lc *st = img->symtab;
	if (!st) return 0;
	const struct nlist64 *nl = (const void *)(img->file + st->symoff);
	const char *strs = (const char *)img->file + st->stroff;
	for (u32_t i = 0; i < st->nsyms; i++) {
		if ((nl[i].n_type & 0x0e) != 0x0e || nl[i].n_strx >= st->strsize) continue;
		if (cstr_bounded_eq(strs + nl[i].n_strx, st->strsize - nl[i].n_strx, name)) {
			u64_t va;
			if (!macho_va_to_loaded(img, nl[i].n_value, 1, &va))
				return 0;
			return va;
		}
	}
	return 0;
}

int macho_slide_header(struct xnu_image *img, u64_t *mh_unslid)
{
	u64_t mh_vm = 0;
	FOR_EACH_LC(img, l) {
		if (l->cmd == LC_SEGMENT_64 && !x_strncmp(((const struct seg64 *)l)->segname, "__TEXT", 16) &&
		    ((const struct seg64 *)l)->fileoff == 0)
			mh_vm = ((const struct seg64 *)l)->vmaddr;
	}
	u64_t mh_va;
	if (!mh_vm || !macho_va_to_loaded(img, mh_vm, sizeof(struct mh64), &mh_va))
		return -ENOEXEC;
	*mh_unslid = mh_vm;
	if (!img->slide)
		return 0;
	unsigned char *mh = (unsigned char *)mh_va;
	const struct mh64 *h = (const void *)mh;
	if (h->sizeofcmds > img->vmhigh - mh_vm - sizeof(struct mh64))
		return -ENOEXEC;
	struct lc *l = (void *)(mh + sizeof(struct mh64)), *e = (void *)(mh + sizeof(struct mh64) + h->sizeofcmds);
	int n = 0;
	for (u32_t ci = 0; ci < h->ncmds && LC_OK(l, e); ci++, l = (void *)((char *)l + l->cmdsize)) {
		if (l->cmd != LC_SEGMENT_64) continue;
		struct seg64 *sg = (void *)l;
		if (l->cmdsize < sizeof(struct seg64) || sg->nsects > (l->cmdsize - sizeof(struct seg64)) / sizeof(struct sect64))
			return -ENOEXEC;
		if (!sg->vmsize) continue;
		sg->vmaddr += img->slide;
		struct sect64 *sc = (void *)(sg + 1);
		for (u32_t i = 0; i < sg->nsects; i++) sc[i].addr += img->slide;
		n++;
	}
	return n;
}
