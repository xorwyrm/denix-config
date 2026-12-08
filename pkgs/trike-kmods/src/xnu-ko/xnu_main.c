// SPDX-License-Identifier: APSL-2.0
/*
 * xnu.ko (x86_64): hosts an x86_64 Mach-O XNU kernel or MH_FILESET kernel
 * collection inside Linux via FKI.
 * Talks to Linux ONLY through ../fki-ko/fki.h and <linux/module.h>.
 */
#include <linux/module.h>
#include "../fki-ko/fki.h"
#include "xrt.h"
#include "macho.h"
#include "adt.h"
#include "world_x86.h"
#include "../xnu-patches/include/linux64_abi.h"
#include "xnu_dyn_abi.h"

#define XNU_HIGH_BASE    0xffffff8000000000ULL
#define XNU_PHYSMAP_SLOT 500
#define XNU_MAX_GB       8
#define X86_PTE_P        (1ULL << 0)
#define X86_PTE_RW       (1ULL << 1)
#define X86_PTE_A        (1ULL << 5)
#define X86_PTE_D        (1ULL << 6)
#define X86_PTE_PS       (1ULL << 7)
#define X86_PTE_NX       (1ULL << 63)

static char *image = "xnu/kernel.macho";
module_param(image, charp, 0444);
static int mode = 2;
module_param(mode, int, 0444);
static int ram_mb = 256;
module_param(ram_mb, int, 0444);
static int dyn_ram = 1;
module_param(dyn_ram, int, 0444);
static int init_mb = 256;
module_param(init_mb, int, 0444);
static int max_ram_mb = 0;
module_param(max_ram_mb, int, 0644);
static char *bootargs = "debug=0x8 serial=3 -v cpus=1 amfi_get_out_of_my_way=1 lp-sip0=0xfff";
module_param(bootargs, charp, 0444);
static char *ramdisk = "";
module_param(ramdisk, charp, 0444);
static char *disk = "";
module_param(disk, charp, 0444);
static char *keystore = "";
module_param(keystore, charp, 0444);
static char *input_in = "";
module_param(input_in, charp, 0444);
static int fb_width = 0;
module_param(fb_width, int, 0444);
static int fb_height = 0;
module_param(fb_height, int, 0444);
static char *fb_dump = "";
module_param(fb_dump, charp, 0444);
static char *root_uuid = "";
module_param(root_uuid, charp, 0444);
static char *preboot_uuid = "";
module_param(preboot_uuid, charp, 0444);
static char *trustcache = "";
module_param(trustcache, charp, 0444);
static int async = 0;
module_param(async, int, 0444);
static int cpu = 0;
module_param(cpu, int, 0444);
static int ncpus = 1;
module_param(ncpus, int, 0444);
static int disk_nosync = 1;
module_param(disk_nosync, int, 0644);

struct xnu_cpu_state xnu_cpu_states[XNU_MAX_CPUS];
struct xnu_cpu_state *xnu_linux_to_cpu[256];
static int xnu_active_ncpus = 1;
static volatile unsigned char xnu_con_lock_flag;

static inline void xnu_con_lock(void)
{
	unsigned int spins = 0;
	while (__atomic_test_and_set(&xnu_con_lock_flag, __ATOMIC_ACQUIRE)) {
		__builtin_ia32_pause();
		if ((++spins & 0x3FFU) == 0)
			fki_yield();
	}
}

static inline void xnu_con_unlock(void)
{
	__atomic_clear(&xnu_con_lock_flag, __ATOMIC_RELEASE);
}

static inline struct xnu_cpu_state *xnu_cur_cpu(void)
{
	int c = fki_cpu_id();
	if (c >= 0 && c < 256 && xnu_linux_to_cpu[c])
		return xnu_linux_to_cpu[c];
	return &xnu_cpu_states[0];
}
static struct fki_domain *xnu_dom;
static volatile int xnu_aborted;
static void *xnu_run_thread;
static int xnu_resources_live;
static int xnu_chan0_open;
static int xnu_chan1_open;
static char xnu_mux_buf[24576];
static unsigned int xnu_mux_len;
static int xnu_mux_active;	/* 0=idle, 1=@FKI1: text line, 2=@FKIS: ascii hdr, 3=@FKIS: base64 payload */
static void *xnu_winsurf_va;
static unsigned long xnu_winsurf_bytes;
static char xnu_surf_hdr_buf[48];
static unsigned int xnu_surf_hdr_len;
static unsigned int xnu_surf_hdr_spaces;
static unsigned int xnu_surf_off;
static unsigned int xnu_surf_flags;
static unsigned char xnu_surf_rle_buf[8];
static unsigned int xnu_surf_rle_len;
static int xnu_surf_b64_vals[4];
static unsigned int xnu_surf_b64_len;

static inline int xnu_b64_val(unsigned char c)
{
	if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
	if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
	if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
	if (c == '+') return 62;
	if (c == '/') return 63;
	if (c == '=') return -2;
	return -1;
}

static void xnu_surf_emit_bytes(const unsigned char *p, unsigned long n)
{
	if (!xnu_winsurf_va || !xnu_winsurf_bytes)
		return;
	if (xnu_surf_flags == 0 /* RAW */) {
		if ((unsigned long)xnu_surf_off < xnu_winsurf_bytes) {
			unsigned long cp = n;
			unsigned long avail = xnu_winsurf_bytes - (unsigned long)xnu_surf_off;
			if (cp > avail) cp = avail;
			x_memcpy((unsigned char *)xnu_winsurf_va + xnu_surf_off, p, cp);
		}
		xnu_surf_off += (unsigned int)n;
		return;
	}
	/* FKI_XNU_SURF_RLE32: pairs of little-endian (u32 count, u32 bgra_pixel) */
	while (n > 0) {
		xnu_surf_rle_buf[xnu_surf_rle_len++] = *p++;
		n--;
		if (xnu_surf_rle_len == 8) {
			unsigned int cnt = (unsigned int)xnu_surf_rle_buf[0] |
					   ((unsigned int)xnu_surf_rle_buf[1] << 8) |
					   ((unsigned int)xnu_surf_rle_buf[2] << 16) |
					   ((unsigned int)xnu_surf_rle_buf[3] << 24);
			unsigned int pix = (unsigned int)xnu_surf_rle_buf[4] |
					   ((unsigned int)xnu_surf_rle_buf[5] << 8) |
					   ((unsigned int)xnu_surf_rle_buf[6] << 16) |
					   ((unsigned int)xnu_surf_rle_buf[7] << 24);
			unsigned int k;
			xnu_surf_rle_len = 0;
			if ((unsigned long)xnu_surf_off + (unsigned long)cnt * 4UL <= xnu_winsurf_bytes) {
				unsigned int *dst = (unsigned int *)((unsigned char *)xnu_winsurf_va + xnu_surf_off);
				for (k = 0; k < cnt; k++)
					dst[k] = pix;
			}
			xnu_surf_off += cnt * 4U;
		}
	}
}

static void xnu_surf_parse_hdr(void)
{
	unsigned int idx = 0, off = 0, flg = 0;
	while (idx < xnu_surf_hdr_len && xnu_surf_hdr_buf[idx] != ' ') {
		char c = xnu_surf_hdr_buf[idx++];
		unsigned int d = 0;
		if (c >= '0' && c <= '9') d = (unsigned int)(c - '0');
		else if (c >= 'a' && c <= 'f') d = (unsigned int)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F') d = (unsigned int)(c - 'A' + 10);
		off = (off << 4) | d;
	}
	if (idx < xnu_surf_hdr_len && xnu_surf_hdr_buf[idx] == ' ')
		idx++;
	while (idx < xnu_surf_hdr_len && xnu_surf_hdr_buf[idx] != ' ') {
		char c = xnu_surf_hdr_buf[idx++];
		if (c >= '0' && c <= '9')
			flg = flg * 10U + (unsigned int)(c - '0');
	}
	xnu_surf_off = off;
	xnu_surf_flags = flg;
	xnu_surf_rle_len = 0;
	xnu_surf_b64_len = 0;
}

static void xnu_console_write_mux(const char *s, unsigned long len)
{
	static const char pfx1[6] = "@FKI1:";
	static const char pfxs[6] = "@FKIS:";
	unsigned long i = 0;

	while (i < len) {
		if (xnu_mux_active == 3) {
			unsigned char c = (unsigned char)s[i++];
			if (c == '\n') {
				xnu_surf_b64_len = 0;
				xnu_surf_rle_len = 0;
				xnu_mux_active = 0;
				continue;
			}
			if (c == '\r')
				continue;
			int v = xnu_b64_val(c);
			if (v == -1)
				continue;
			xnu_surf_b64_vals[xnu_surf_b64_len++] = v;
			if (xnu_surf_b64_len == 4) {
				unsigned char out[3];
				int v0 = xnu_surf_b64_vals[0];
				int v1 = xnu_surf_b64_vals[1];
				int v2 = xnu_surf_b64_vals[2];
				int v3 = xnu_surf_b64_vals[3];
				xnu_surf_b64_len = 0;
				if (v0 >= 0 && v1 >= 0) {
					unsigned long out_n = 1;
					out[0] = (unsigned char)((v0 << 2) | (v1 >> 4));
					if (v2 >= 0) {
						out[1] = (unsigned char)(((v1 & 0xF) << 4) | (v2 >> 2));
						out_n = 2;
						if (v3 >= 0) {
							out[2] = (unsigned char)(((v2 & 3) << 6) | v3);
							out_n = 3;
						}
					}
					xnu_surf_emit_bytes(out, out_n);
				}
			}
			continue;
		}
		if (xnu_mux_active == 2) {
			char c = s[i++];
			if (c == '\n') {
				xnu_mux_active = 0;
				continue;
			}
			if (c == '\r')
				continue;
			if (c == ' ') {
				xnu_surf_hdr_spaces++;
				if (xnu_surf_hdr_spaces >= 2) {
					xnu_surf_parse_hdr();
					xnu_mux_active = 3;
					continue;
				}
			}
			if (xnu_surf_hdr_len < sizeof(xnu_surf_hdr_buf) - 1)
				xnu_surf_hdr_buf[xnu_surf_hdr_len++] = c;
			continue;
		}

		char c = s[i++];
		if (xnu_mux_len == 0 && xnu_mux_active == 0) {
			if (c == '@') {
				xnu_mux_buf[xnu_mux_len++] = c;
				continue;
			}
			fki_dom_chan_write(xnu_dom, 0, &c, 1);
			continue;
		}
		if (xnu_mux_active == 0) {
			int match1 = (xnu_mux_len < 6 && c == pfx1[xnu_mux_len]);
			int matchs = (xnu_mux_len < 6 && c == pfxs[xnu_mux_len]);
			if (xnu_mux_len >= 5) {
				match1 = (xnu_mux_buf[4] == '1' && c == ':');
				matchs = (xnu_mux_buf[4] == 'S' && c == ':');
			}
			if (match1 || matchs) {
				xnu_mux_buf[xnu_mux_len++] = c;
				if (xnu_mux_len == 6) {
					if (xnu_mux_buf[4] == '1') {
						xnu_mux_active = 1;
					} else {
						xnu_mux_active = 2;
						xnu_surf_hdr_len = 0;
						xnu_surf_hdr_spaces = 0;
					}
					xnu_mux_len = 0;
				}
				continue;
			}
			/* Prefix mismatch: flush buffered bytes + current char to chan0 */
			fki_dom_chan_write(xnu_dom, 0, xnu_mux_buf, xnu_mux_len);
			xnu_mux_len = 0;
			if (c == '@') {
				xnu_mux_buf[xnu_mux_len++] = c;
			} else {
				fki_dom_chan_write(xnu_dom, 0, &c, 1);
			}
			continue;
		}
		/* Inside @FKI1: line -> accumulate until '\n' and send to chan1 */
		if (c == '\r')
			continue;
		if (xnu_mux_len < sizeof(xnu_mux_buf) - 1)
			xnu_mux_buf[xnu_mux_len++] = c;
		if (c == '\n' || xnu_mux_len == sizeof(xnu_mux_buf) - 1) {
			if (xnu_chan1_open)
				fki_dom_chan_write(xnu_dom, 1, xnu_mux_buf, xnu_mux_len);
			xnu_mux_len = 0;
			xnu_mux_active = 0;
		}
	}
}
static struct xnu_image img;
#define XNU_DYN_MAX_CHUNKS    8192U /* up to 16 GiB dynamic 2 MiB chunks */
#define XNU_META_MAX_PAGES    4096U /* demand-mapped PT/PD/attr/pvlock pages */

struct xnu_dyn_chunk_rec {
	u64_t pa;
	struct fki_region pvh_pages[4]; /* 512 * 32 == 4 * 4096 exact private pv_head_table pages */
	u64_t direct_pt_pa;
	u64_t live_mask[8];             /* 512-bit live 4 KiB page mask (1=held by XNU, 0=returned to Linux) */
	unsigned int live_count;
	int in_use;
	int boot_pinned;
	int init_free;
};

static struct fki_region xnu_pd;
static struct fki_region xnu_pml4_510_pdpt;
static struct fki_region xnu_boot_chunks[XNU_BOOT_MAX_CHUNKS];
static unsigned int xnu_boot_chunks_cnt;
static struct xnu_dyn_chunk_rec *xnu_dyn_recs;
static struct fki_region *xnu_meta_pages;
static unsigned int xnu_meta_pages_cnt;
static struct fki_region xnu_meta_reg;
static struct xnu_dyn_mem_meta *xnu_dyn_meta;
static struct fki_region xnu_bitmap_regs[4];
static unsigned int *xnu_chunk_bitmap;
static struct fki_region xnu_fb_mem;
static void *xnu_shrinker_handle;
static volatile unsigned char xnu_dyn_lock_flag;

static unsigned long long *window_l1;
static fki_u64 window_l1_pa;
static int window_installed;
static int xnu_pml4_510_installed;

static inline void xnu_dyn_lock(void)
{
	unsigned int spins = 0;
	while (__atomic_test_and_set(&xnu_dyn_lock_flag, __ATOMIC_ACQUIRE)) {
		__builtin_ia32_pause();
		if ((++spins & 0x3FFU) == 0)
			fki_yield();
	}
}

static inline void xnu_dyn_unlock(void)
{
	__atomic_clear(&xnu_dyn_lock_flag, __ATOMIC_RELEASE);
}

static int xnu_dyn_cur_mb_get(char *buf, const struct kernel_param *kp)
{
	long long pages = xnu_dyn_meta ? __atomic_load_n(&xnu_dyn_meta->cur_dyn_pages, __ATOMIC_RELAXED) : 0;
	long long boot_pages = (long long)xnu_boot_chunks_cnt * 512LL;
	return sprintf(buf, "%lld\n", (pages + boot_pages) >> 8);
}
static const struct kernel_param_ops xnu_dyn_cur_mb_ops = { .get = xnu_dyn_cur_mb_get };
module_param_cb(dyn_cur_mb, &xnu_dyn_cur_mb_ops, NULL, 0444);

static int xnu_dyn_grows_get(char *buf, const struct kernel_param *kp)
{
	long long v = xnu_dyn_meta ? __atomic_load_n(&xnu_dyn_meta->total_grow_pages, __ATOMIC_RELAXED) : 0;
	return sprintf(buf, "%lld\n", v >> 8);
}
static const struct kernel_param_ops xnu_dyn_grows_ops = { .get = xnu_dyn_grows_get };
module_param_cb(dyn_grows_mb, &xnu_dyn_grows_ops, NULL, 0444);

static int xnu_dyn_shrinks_get(char *buf, const struct kernel_param *kp)
{
	long long v = xnu_dyn_meta ? __atomic_load_n(&xnu_dyn_meta->total_shrink_pages, __ATOMIC_RELAXED) : 0;
	return sprintf(buf, "%lld\n", v >> 8);
}
static const struct kernel_param_ops xnu_dyn_shrinks_ops = { .get = xnu_dyn_shrinks_get };
module_param_cb(dyn_shrinks_mb, &xnu_dyn_shrinks_ops, NULL, 0444);

static int xnu_reclaim_mb_set(const char *val, const struct kernel_param *kp)
{
	unsigned long mb = 0;
	int err = kstrtoul(val, 10, &mb);
	if (err)
		return err;
	if (xnu_dyn_meta && mb > 0) {
		__atomic_add_fetch(&xnu_dyn_meta->reclaim_req_pages, (long long)(mb << 8), __ATOMIC_SEQ_CST);
		if (xnu_dom) {
			for (int i = 0; i < xnu_active_ncpus; i++)
				fki_dom_kick_cpu(xnu_dom, xnu_cpu_states[i].linux_cpu);
		}
	}
	return 0;
}
static int xnu_reclaim_mb_get(char *buf, const struct kernel_param *kp)
{
	long long req = xnu_dyn_meta ? __atomic_load_n(&xnu_dyn_meta->reclaim_req_pages, __ATOMIC_RELAXED) : 0;
	long long done = xnu_dyn_meta ? __atomic_load_n(&xnu_dyn_meta->reclaim_done_pages, __ATOMIC_RELAXED) : 0;
	return sprintf(buf, "req_mb=%lld done_mb=%lld\n", req >> 8, done >> 8);
}
static const struct kernel_param_ops xnu_reclaim_mb_ops = {
	.set = xnu_reclaim_mb_set,
	.get = xnu_reclaim_mb_get,
};
module_param_cb(reclaim_mb, &xnu_reclaim_mb_ops, NULL, 0644);
static void *blob;
static void *rd_blob;
static const void *rd_data;
static unsigned long rd_size;
static void *tc_blob;
static const void *tc_data;
static unsigned long tc_size;
static void *disk_file;
static fki_u64 disk_bytes;
static void *ks_file;
static fki_u64 ks_bytes;
static void *input_file;
static fki_u64 input_pos;
static void *fb_file;
static void *fb_thread;
static void *fb_linux_va;
static u64_t fb_va, fb_pa, fb_bytes;
static u64_t a_pf_tramp, a_pf_rip, a_pf_far, a_pf_err, a_pf_busy;
static u64_t a_tss_sp0_ptr;
static u64_t a_slave_entry;

static void logs(const char *s) { fki_log(s, x_strlen(s)); }
static void logkv(const char *k, u64_t v)
{
	char buf[128];
	char *p = buf;
	while (*k && p < buf + sizeof(buf) - 20)
		*p++ = *k++;
	*p++ = ' '; *p++ = '0'; *p++ = 'x';
	for (int i = 60; i >= 0; i -= 4)
		*p++ = "0123456789abcdef"[(v >> i) & 15];
	*p = 0;
	logs(buf);
}

static void chan0_line(const char *s, unsigned long len)
{
	static const char nl = '\n';
	xnu_con_lock();
	if (len)
		fki_dom_chan_write(xnu_dom, 0, s, len);
	fki_dom_chan_write(xnu_dom, 0, &nl, 1);
	xnu_con_unlock();
}

static inline void refresh_tss_sp0(void)
{
	if (a_tss_sp0_ptr)
		*(volatile u64_t *)a_tss_sp0_ptr = (u64_t)(unsigned long)fki_tss_sp0_ptr();
}

static int fb_dump_fn(void *arg)
{
	u64_t seq = 0;
	(void)arg;
	while (!fki_thread_should_stop()) {
		if (fb_file && fb_linux_va && fb_bytes) {
			seq++;
			fki_file_pwrite(fb_file, &seq, sizeof(seq), fb_bytes);
			fki_file_pwrite(fb_file, fb_linux_va, (unsigned long)fb_bytes, 0);
			seq++;
			fki_file_pwrite(fb_file, &seq, sizeof(seq), fb_bytes);
		}
		fki_msleep(100);
	}
	return 0;
}

static u64_t *xnu_alloc_meta_page_locked(u64_t *pa_out)
{
	struct fki_region r;
	if (!xnu_meta_pages || xnu_meta_pages_cnt >= XNU_META_MAX_PAGES)
		return 0;
	if (fki_chunk_alloc_meta(0, &r) != 0)
		return 0;
	xnu_meta_pages[xnu_meta_pages_cnt++] = r;
	if (pa_out)
		*pa_out = (u64_t)r.pa;
	return (u64_t *)r.va;
}

static int xnu_510_map_4k_locked(u64_t va, u64_t pa, u64_t flags)
{
	unsigned int i3 = (unsigned int)((va >> 30) & 511U);
	unsigned int i2 = (unsigned int)((va >> 21) & 511U);
	unsigned int i1 = (unsigned int)((va >> 12) & 511U);
	u64_t *pd, *pt;
	u64_t tpa = 0;

	if (!window_l1)
		return -22;
	if (!(window_l1[i3] & X86_PTE_P)) {
		if (!xnu_alloc_meta_page_locked(&tpa))
			return -12;
		fki_window_set(&window_l1[i3], (tpa & ~0xfffULL) | X86_PTE_P | X86_PTE_RW | X86_PTE_A);
	}
	pd = (u64_t *)fki_phys_to_virt(window_l1[i3] & 0x000ffffffffff000ULL);
	if (!(pd[i2] & X86_PTE_P)) {
		if (!xnu_alloc_meta_page_locked(&tpa))
			return -12;
		pd[i2] = (tpa & ~0xfffULL) | X86_PTE_P | X86_PTE_RW | X86_PTE_A;
	}
	pt = (u64_t *)fki_phys_to_virt(pd[i2] & 0x000ffffffffff000ULL);
	pt[i1] = (pa & ~0xfffULL) | flags;
	return 0;
}

static void xnu_510_unmap_4k_locked(u64_t va)
{
	unsigned int i3 = (unsigned int)((va >> 30) & 511U);
	unsigned int i2 = (unsigned int)((va >> 21) & 511U);
	unsigned int i1 = (unsigned int)((va >> 12) & 511U);
	u64_t *pd, *pt;

	if (!window_l1 || !(window_l1[i3] & X86_PTE_P)) return;
	pd = (u64_t *)fki_phys_to_virt(window_l1[i3] & 0x000ffffffffff000ULL);
	if (!(pd[i2] & X86_PTE_P)) return;
	pt = (u64_t *)fki_phys_to_virt(pd[i2] & 0x000ffffffffff000ULL);
	__atomic_store_n(&pt[i1], 0ULL, __ATOMIC_RELEASE);
}

static u64_t xnu_510_lookup_4k_locked(u64_t va)
{
	unsigned int i3 = (unsigned int)((va >> 30) & 511U);
	unsigned int i2 = (unsigned int)((va >> 21) & 511U);
	unsigned int i1 = (unsigned int)((va >> 12) & 511U);
	u64_t *pd, *pt;

	if (!window_l1 || !(window_l1[i3] & X86_PTE_P)) return 0;
	pd = (u64_t *)fki_phys_to_virt(window_l1[i3] & 0x000ffffffffff000ULL);
	if (!(pd[i2] & X86_PTE_P)) return 0;
	pt = (u64_t *)fki_phys_to_virt(pd[i2] & 0x000ffffffffff000ULL);
	return pt[i1];
}

static inline void xnu_chunk_bitmap_set(u64_t pa)
{
	u64_t bit = pa >> XNU_DYN_CHUNK_SHIFT;
	if (xnu_chunk_bitmap && bit < 131072ULL)
		__atomic_or_fetch(&xnu_chunk_bitmap[bit >> 5], 1U << (bit & 31U), __ATOMIC_RELEASE);
}

static inline void xnu_chunk_bitmap_clear(u64_t pa)
{
	u64_t bit = pa >> XNU_DYN_CHUNK_SHIFT;
	if (xnu_chunk_bitmap && bit < 131072ULL)
		__atomic_and_fetch(&xnu_chunk_bitmap[bit >> 5], ~(1U << (bit & 31U)), __ATOMIC_RELEASE);
}

static int xnu_ensure_sparse_page_locked(u64_t va_page)
{
	u64_t pa = 0;
	if (xnu_510_lookup_4k_locked(va_page) & X86_PTE_P)
		return 0;
	if (!xnu_alloc_meta_page_locked(&pa))
		return -12;
	return xnu_510_map_4k_locked(va_page, pa,
				     X86_PTE_P | X86_PTE_RW | X86_PTE_A | X86_PTE_D | X86_PTE_NX);
}

static int xnu_map_chunk_510_locked(struct xnu_dyn_chunk_rec *rec, int mark_managed)
{
	u64_t pa = rec->pa;
	u64_t base_frame = pa >> 12;
	u64_t pvh_base = XNU_DYN_PVH_VA + base_frame * 32ULL;
	u64_t attr_page = XNU_DYN_ATTR_VA + (base_frame & ~4095ULL);
	u64_t pvlock_page = XNU_DYN_PVLOCK_VA + ((base_frame >> 3) & ~4095ULL);
	int err, k;

	/* 1. Ensure sparse pmap_phys_attributes & pv_lock_table pages exist */
	err = xnu_ensure_sparse_page_locked(attr_page);
	if (err) return err;
	err = xnu_ensure_sparse_page_locked(pvlock_page);
	if (err) return err;

	/* 2. Allocate & map 4 exact private 4 KiB pv_head_table pages (512 * 32 == 4 * 4096) */
	for (k = 0; k < 4; k++) {
		if (!rec->pvh_pages[k].va) {
			err = fki_chunk_alloc_meta(0, &rec->pvh_pages[k]);
			if (err) goto err_pvh;
		}
		err = xnu_510_map_4k_locked(pvh_base + ((u64_t)k << 12), (u64_t)rec->pvh_pages[k].pa,
					    X86_PTE_P | X86_PTE_RW | X86_PTE_A | X86_PTE_D | X86_PTE_NX);
		if (err) goto err_pvh;
	}

	/* 3. Map 512 4 KiB PTEs at XNU_DIRECT_BASE + pa */
	for (k = 0; k < 512; k++) {
		u64_t p = pa + ((u64_t)k << 12);
		err = xnu_510_map_4k_locked(XNU_DIRECT_BASE + p, p,
					    X86_PTE_P | X86_PTE_RW | X86_PTE_A | X86_PTE_D | X86_PTE_NX);
		if (err) goto err_pvh;
	}

	/* 4. Mark PHYS_MANAGED (bit 0) in pmap_phys_attributes for dynamically added chunks */
	if (mark_managed) {
		u64_t attr_pte = xnu_510_lookup_4k_locked(attr_page);
		unsigned char *attr_va = (unsigned char *)fki_phys_to_virt(attr_pte & 0x000ffffffffff000ULL);
		unsigned int off = (unsigned int)(base_frame & 4095ULL);
		for (k = 0; k < 512; k++)
			attr_va[off + (unsigned int)k] = 0x01; /* PHYS_MANAGED */
	}

	__sync_synchronize();
	xnu_chunk_bitmap_set(pa);
	return 0;

err_pvh:
	for (k = 0; k < 4; k++) {
		if (rec->pvh_pages[k].va) {
			xnu_510_unmap_4k_locked(pvh_base + ((u64_t)k << 12));
			fki_chunk_free(&rec->pvh_pages[k]);
		}
	}
	return err;
}

static u64_t xnu_soft_max_pages(void)
{
	u64_t host_mb = fki_host_mem_total_bytes() >> 20;
	u64_t cap_mb;
	if (max_ram_mb > 0) {
		cap_mb = (u64_t)max_ram_mb;
	} else {
		cap_mb = (host_mb * 3ULL) / 4ULL;
		if ((u64_t)ram_mb > cap_mb && (u64_t)ram_mb < host_mb)
			cap_mb = (u64_t)ram_mb;
	}
	if (cap_mb < 128ULL)
		cap_mb = 128ULL;
	if ((cap_mb >> 1) > XNU_DYN_MAX_CHUNKS)
		cap_mb = (u64_t)XNU_DYN_MAX_CHUNKS << 1;
	return cap_mb << 8;
}

static int xnu_dyn_alloc_chunk_locked(int init_free, u64_t *out_pa)
{
	struct xnu_dyn_chunk_rec *rec = 0;
	struct fki_region mem;
	unsigned int i;
	int err;

	if (!xnu_dyn_recs || !xnu_dyn_meta)
		return -22;
	if (!init_free) {
		long long cur = __atomic_load_n(&xnu_dyn_meta->cur_dyn_pages, __ATOMIC_RELAXED) +
				(long long)xnu_boot_chunks_cnt * 512LL;
		if ((u64_t)cur + 512ULL > xnu_soft_max_pages())
			return -12;
	}

	for (i = 0; i < XNU_DYN_MAX_CHUNKS; i++) {
		if (!xnu_dyn_recs[i].in_use) {
			rec = &xnu_dyn_recs[i];
			break;
		}
	}
	if (!rec)
		return -12;

	/* Split-page 2 MiB allocation so ANY individual 4 KiB page can be returned to Linux! */
	err = fki_chunk_split_alloc(9, &mem, init_free ? 1 : 0);
	if (err)
		return err;
	if ((u64_t)mem.pa + (u64_t)mem.size > XNU_DYN_MAX_PA) {
		for (i = 0; i < 512; i++)
			fki_split_page_free(mem.pa + ((u64_t)i << 12));
		return -34;
	}

	memset(rec, 0, sizeof(*rec));
	rec->pa = (u64_t)mem.pa;
	rec->in_use = 1;
	rec->boot_pinned = 0;
	rec->init_free = init_free;
	rec->live_count = 512;
	for (i = 0; i < 8; i++)
		rec->live_mask[i] = ~0ULL;

	err = xnu_map_chunk_510_locked(rec, init_free ? 0 : 1);
	if (err) {
		for (i = 0; i < 512; i++)
			fki_split_page_free(rec->pa + ((u64_t)i << 12));
		rec->in_use = 0;
		return err;
	}
	__atomic_add_fetch(&xnu_dyn_meta->cur_dyn_pages, 512LL, __ATOMIC_SEQ_CST);
	if (!init_free)
		__atomic_add_fetch(&xnu_dyn_meta->total_grow_pages, 512LL, __ATOMIC_SEQ_CST);
	if (out_pa)
		*out_pa = rec->pa;
	return 0;
}

static u64_t xnu_free_ok_buf[512];

static unsigned long xnu_dyn_free_pages_locked(u64_t *pa_arr, unsigned long count)
{
	unsigned long freed = 0, idx;
	unsigned int i;

	if (!xnu_dyn_recs || !xnu_dyn_meta || !pa_arr || !count)
		return 0;
	if (count > 512)
		count = 512;

	/* Pass 1: unmap 4 KiB direct-map PTEs and record ONLY validated pages in xnu_free_ok_buf */
	for (idx = 0; idx < count; idx++) {
		u64_t pa = pa_arr[idx] & ~0xfffULL;
		u64_t cpa = pa & ~(XNU_DYN_CHUNK_BYTES - 1ULL);
		unsigned int pg = (unsigned int)((pa >> 12) & 511U);
		struct xnu_dyn_chunk_rec *rec = 0;

		if (!pa)
			continue;
		for (i = 0; i < XNU_DYN_MAX_CHUNKS; i++) {
			if (xnu_dyn_recs[i].in_use && xnu_dyn_recs[i].pa == cpa) {
				rec = &xnu_dyn_recs[i];
				break;
			}
		}
		if (!rec || rec->boot_pinned)
			continue;
		if (!(rec->live_mask[pg >> 6] & (1ULL << (pg & 63U))))
			continue;
		rec->live_mask[pg >> 6] &= ~(1ULL << (pg & 63U));
		rec->live_count--;
		xnu_510_unmap_4k_locked(XNU_DIRECT_BASE + pa);
		xnu_free_ok_buf[freed++] = pa;
		pa_arr[idx] = 0ULL;
	}

	if (!freed)
		return 0;

	/* Global TLB shootdown ONCE for the entire batch before returning pages to Linux! */
	fki_tlb_flush_all();

	/* Pass 2: return ONLY validated 4 KiB pages to Linux buddy allocator! */
	for (idx = 0; idx < freed; idx++)
		fki_split_page_free(xnu_free_ok_buf[idx]);

	/* Pass 3: if any 2 MiB chunk now has 0 live pages, free its 4 private pv_head_table pages too */
	for (i = 0; i < XNU_DYN_MAX_CHUNKS; i++) {
		struct xnu_dyn_chunk_rec *rec = &xnu_dyn_recs[i];
		if (rec->in_use && !rec->boot_pinned && rec->live_count == 0) {
			u64_t pvh_base = XNU_DYN_PVH_VA + (rec->pa >> 12) * 32ULL;
			int k;
			xnu_chunk_bitmap_clear(rec->pa);
			for (k = 0; k < 4; k++)
				xnu_510_unmap_4k_locked(pvh_base + ((u64_t)k << 12));
			fki_tlb_flush_all();
			for (k = 0; k < 4; k++)
				fki_chunk_free(&rec->pvh_pages[k]);
			rec->in_use = 0;
		}
	}

	__atomic_sub_fetch(&xnu_dyn_meta->cur_dyn_pages, (long long)freed, __ATOMIC_SEQ_CST);
	__atomic_add_fetch(&xnu_dyn_meta->total_shrink_pages, (long long)freed, __ATOMIC_SEQ_CST);
	return freed;
}

static unsigned long xnu_shrink_cb(void *ctx, unsigned long nr_to_scan, int do_scan)
{
	long long free_pages, cur_pages, floor_pages, reclaimable;

	(void)ctx;
	if (!xnu_dyn_meta || __atomic_load_n(&xnu_aborted, __ATOMIC_ACQUIRE))
		return do_scan ? ~0UL : 0;

	cur_pages = __atomic_load_n(&xnu_dyn_meta->cur_dyn_pages, __ATOMIC_RELAXED);
	floor_pages = 16384LL; /* keep >= 64 MiB dynamic floor */
	if (cur_pages <= floor_pages)
		return do_scan ? ~0UL : 0;

	free_pages = __atomic_load_n(&xnu_dyn_meta->cur_free_pages, __ATOMIC_RELAXED);
	reclaimable = (free_pages > 8192LL) ? (free_pages - 8192LL) : 0;
	if (reclaimable > cur_pages - floor_pages)
		reclaimable = cur_pages - floor_pages;
	if (reclaimable <= 0)
		return do_scan ? ~0UL : 0;

	if (!do_scan)
		return (unsigned long)(reclaimable >> 4); /* report in 64 KiB units */

	{
		long long want = (long long)(nr_to_scan << 4);
		long long pending = __atomic_load_n(&xnu_dyn_meta->reclaim_req_pages, __ATOMIC_RELAXED) -
				    __atomic_load_n(&xnu_dyn_meta->reclaim_done_pages, __ATOMIC_RELAXED);
		if (want < 1024LL) want = 1024LL; /* >= 4 MiB */
		if (want > 8192LL) want = 8192LL; /* <= 32 MiB per burst */
		if (want > reclaimable) want = reclaimable;
		if (pending < want) {
			__atomic_add_fetch(&xnu_dyn_meta->reclaim_req_pages, want - pending, __ATOMIC_SEQ_CST);
			if (xnu_dom) {
				for (int i = 0; i < xnu_active_ncpus; i++)
					fki_dom_kick_cpu(xnu_dom, xnu_cpu_states[i].linux_cpu);
			}
		}
		return ~0UL; /* SHRINK_STOP: async balloon reclaim by XNU thread */
	}
}

static void xnu_window_teardown(void);

static int xnu_window_setup(unsigned long bytes, unsigned long boot_bytes)
{
	fki_u64 l1_pa = 0;
	u64_t *pd;
	unsigned long target_init_mb, init_dyn_chunks, boot_chunks;
	unsigned int i;
	int err;

	boot_chunks = (boot_bytes + XNU_DYN_CHUNK_BYTES - 1ULL) >> XNU_DYN_CHUNK_SHIFT;
	if (boot_chunks < 24UL) boot_chunks = 24UL; /* >= 48 MiB static boot window */
	if (boot_chunks > XNU_BOOT_MAX_CHUNKS) boot_chunks = XNU_BOOT_MAX_CHUNKS;

	if (dyn_ram) {
		target_init_mb = (init_mb >= 128) ? (unsigned long)init_mb : 128UL;
		if ((bytes >> 20) >= 128 && (bytes >> 20) < target_init_mb)
			target_init_mb = bytes >> 20;
	} else {
		target_init_mb = (bytes + (2UL << 20) - 1) >> 20;
		if (target_init_mb < 128UL) target_init_mb = 128UL;
	}
	if (target_init_mb < (boot_chunks * 2UL + 64UL))
		target_init_mb = boot_chunks * 2UL + 64UL;
	init_dyn_chunks = (target_init_mb - boot_chunks * 2UL) >> 1;
	if (init_dyn_chunks < 32UL) init_dyn_chunks = 32UL;
	if (init_dyn_chunks > 256UL) init_dyn_chunks = 256UL; /* keep initial EFI mmap compact; grow seamlessly! */

	err = fki_window_l1(XNU_HIGH_BASE, &window_l1, &l1_pa);
	if (err) {
		logs("xnu: fki_window_l1(0xffffff8000000000) failed");
		return err;
	}
	if (window_l1[0] & X86_PTE_P) {
		logs("xnu: PDPT[0] is already occupied");
		return -16;
	}

	xnu_dyn_recs = (struct xnu_dyn_chunk_rec *)fki_kvzalloc(sizeof(*xnu_dyn_recs) * XNU_DYN_MAX_CHUNKS);
	xnu_meta_pages = (struct fki_region *)fki_kvzalloc(sizeof(*xnu_meta_pages) * XNU_META_MAX_PAGES);
	if (!xnu_dyn_recs || !xnu_meta_pages) {
		err = -12;
		goto err_fail;
	}

	err = fki_chunk_alloc_meta(0, &xnu_pd);
	if (err) goto err_fail;
	err = fki_chunk_alloc_meta(0, &xnu_pml4_510_pdpt);
	if (err) goto err_fail;
	err = fki_chunk_alloc_meta(0, &xnu_meta_reg);
	if (err) goto err_fail;
	xnu_dyn_meta = (struct xnu_dyn_mem_meta *)xnu_meta_reg.va;

	for (i = 0; i < 4; i++) {
		err = fki_chunk_alloc_meta(0, &xnu_bitmap_regs[i]);
		if (err) goto err_fail;
	}
	/* Note: bitmap pages may not be physically contiguous; map them contiguously at XNU_DYN_BITMAP_VA! */
	err = xnu_510_map_4k_locked(XNU_DYN_META_VA, (u64_t)xnu_meta_reg.pa,
				    X86_PTE_P | X86_PTE_RW | X86_PTE_A | X86_PTE_D | X86_PTE_NX);
	if (err) goto err_fail;
	for (i = 0; i < 4; i++) {
		err = xnu_510_map_4k_locked(XNU_DYN_BITMAP_VA + ((u64_t)i << 12), (u64_t)xnu_bitmap_regs[i].pa,
					    X86_PTE_P | X86_PTE_RW | X86_PTE_A | X86_PTE_D | X86_PTE_NX);
		if (err) goto err_fail;
	}

	xnu_pml4_510_installed = 1;
	xnu_dyn_meta->pml4_510_desc = 0;
	xnu_chunk_bitmap = (unsigned int *)XNU_DYN_BITMAP_VA;

	/* Populate shared dynamic RAM metadata */
	xnu_dyn_meta->magic = XNU_DYN_META_MAGIC;
	xnu_dyn_meta->direct_base = XNU_DIRECT_BASE;
	xnu_dyn_meta->direct_bytes = XNU_DIRECT_BYTES;
	xnu_dyn_meta->pvh_va = XNU_DYN_PVH_VA;
	xnu_dyn_meta->attr_va = XNU_DYN_ATTR_VA;
	xnu_dyn_meta->pvlock_va = XNU_DYN_PVLOCK_VA;
	xnu_dyn_meta->chunk_bitmap_va = XNU_DYN_BITMAP_VA;
	xnu_dyn_meta->max_frame = XNU_DYN_MAX_FRAME;
	xnu_dyn_meta->host_total_bytes = fki_host_mem_total_bytes();
	xnu_dyn_meta->soft_max_mb = xnu_soft_max_pages() >> 8;
	xnu_dyn_meta->init_mb = target_init_mb;

	/* 1. Allocate static boot window as non-contiguous 2 MiB buddy chunks (ZERO CMA!) */
	pd = (u64_t *)xnu_pd.va;
	xnu_boot_chunks_cnt = 0;
	for (i = 0; i < (unsigned int)boot_chunks; i++) {
		struct xnu_dyn_chunk_rec *rec = &xnu_dyn_recs[i];
		err = fki_chunk_alloc_meta(9, &xnu_boot_chunks[i]);
		if (err) goto err_fail;
		if ((u64_t)xnu_boot_chunks[i].pa + XNU_DYN_CHUNK_BYTES > XNU_DYN_MAX_PA) {
			fki_chunk_free(&xnu_boot_chunks[i]);
			err = -34;
			goto err_fail;
		}
		xnu_boot_chunks_cnt = i + 1;
		xnu_dyn_meta->boot_chunk_pa[i] = (u64_t)xnu_boot_chunks[i].pa;
		pd[i] = ((u64_t)xnu_boot_chunks[i].pa & ~0x1fffffULL) |
			X86_PTE_P | X86_PTE_RW | X86_PTE_A | X86_PTE_D | X86_PTE_PS;

		memset(rec, 0, sizeof(*rec));
		rec->pa = (u64_t)xnu_boot_chunks[i].pa;
		rec->in_use = 1;
		rec->boot_pinned = 1;
		rec->init_free = 0;
		rec->live_count = 512;
		err = xnu_map_chunk_510_locked(rec, 0);
		if (err) {
			rec->in_use = 0;
			goto err_fail;
		}
	}
	xnu_dyn_meta->boot_chunk_count = xnu_boot_chunks_cnt;

	/* 2. Allocate initial free DRAM as split-page 2 MiB chunks (ZERO CMA, 4 KiB shrinkable!) */
	for (i = 0; i < (unsigned int)init_dyn_chunks; i++) {
		err = xnu_dyn_alloc_chunk_locked(1, 0);
		if (err) {
			if (i >= 32) break;
			goto err_fail;
		}
	}

	window_l1_pa = l1_pa;
	fki_window_set(&window_l1[0], ((u64_t)xnu_pd.pa & ~0xfffULL) | X86_PTE_P | X86_PTE_RW | X86_PTE_A);
	window_installed = 1;

	if (dyn_ram)
		xnu_shrinker_handle = fki_shrinker_add("xnu", xnu_shrink_cb, 0);

	logkv("xnu: dynamic shared RAM enabled (zero CMA), init MiB",
	      ((u64_t)xnu_boot_chunks_cnt * 2ULL) + ((u64_t)xnu_dyn_meta->cur_dyn_pages >> 8));
	logkv("xnu: dynamic shared RAM soft max MiB", xnu_dyn_meta->soft_max_mb);
	logkv("xnu: mapped high window at", XNU_HIGH_BASE);
	logkv("xnu: direct physmap PML4[511] PDPT[352] at", XNU_DIRECT_BASE);
	logkv("xnu: level3_kernel_pgt pa", window_l1_pa);
	return 0;

err_fail:
	xnu_window_teardown();
	return err;
}

static void xnu_window_teardown(void)
{
	unsigned int i, k;

	if (xnu_shrinker_handle) {
		fki_shrinker_del(xnu_shrinker_handle);
		xnu_shrinker_handle = 0;
	}
	if (window_installed && window_l1) {
		for (i = 0; i < 496; i++) {
			if (window_l1[i])
				fki_window_set(&window_l1[i], 0);
		}
		window_installed = 0;
	}
	if (xnu_pml4_510_installed && window_l1) {
		for (i = XNU_DYN_PDPT_FIRST; i <= XNU_DYN_PDPT_LAST; i++) {
			if (window_l1[i])
				fki_window_set(&window_l1[i], 0);
		}
		xnu_pml4_510_installed = 0;
	}
	if (xnu_dyn_recs) {
		for (i = 0; i < XNU_DYN_MAX_CHUNKS; i++) {
			struct xnu_dyn_chunk_rec *rec = &xnu_dyn_recs[i];
			if (!rec->in_use)
				continue;
			for (k = 0; k < 4; k++)
				fki_chunk_free(&rec->pvh_pages[k]);
			if (!rec->boot_pinned) {
				unsigned int pg;
				for (pg = 0; pg < 512; pg++) {
					if (rec->live_mask[pg >> 6] & (1ULL << (pg & 63U)))
						fki_split_page_free(rec->pa + ((u64_t)pg << 12));
				}
			}
			rec->in_use = 0;
		}
		fki_kvfree(xnu_dyn_recs);
		xnu_dyn_recs = 0;
	}
	for (i = 0; i < xnu_boot_chunks_cnt; i++)
		fki_chunk_free(&xnu_boot_chunks[i]);
	xnu_boot_chunks_cnt = 0;
	if (xnu_meta_pages) {
		for (i = 0; i < xnu_meta_pages_cnt; i++)
			fki_chunk_free(&xnu_meta_pages[i]);
		fki_kvfree(xnu_meta_pages);
		xnu_meta_pages = 0;
		xnu_meta_pages_cnt = 0;
	}
	for (i = 0; i < 4; i++)
		fki_chunk_free(&xnu_bitmap_regs[i]);
	fki_chunk_free(&xnu_meta_reg);
	fki_chunk_free(&xnu_pml4_510_pdpt);
	fki_chunk_free(&xnu_pd);
	if (xnu_fb_mem.va) {
		fki_contig_free(&xnu_fb_mem);
		xnu_fb_mem.va = 0;
	}
	xnu_dyn_meta = 0;
	xnu_chunk_bitmap = 0;
}

static u64_t xnu_pf_last_far[XNU_MAX_CPUS];
static u64_t xnu_pf_last_rip[XNU_MAX_CPUS];
static u64_t xnu_pf_last_esr[XNU_MAX_CPUS];
static u64_t xnu_pf_last_tsc[XNU_MAX_CPUS];
static u32_t xnu_pf_repeat[XNU_MAX_CPUS];

static int xnu_fault_handler(unsigned long far, unsigned long esr, void *regs)
{
	unsigned long rip = fki_regs_pc(regs);
	unsigned long rsp = fki_regs_lr(regs);

	/* Route recoverable data #PF from XNU text into per-CPU vm_fault / copyio recovery */
	{
		struct xnu_cpu_state *st = xnu_cur_cpu();
		int cidx = st ? (st->xnu_cpu_idx & 7) : 0;
		volatile u64_t *pf_busy = a_pf_busy ? &((volatile u64_t *)a_pf_busy)[cidx] : 0;
		u64_t now_tsc = fki_counter();
		if (far == xnu_pf_last_far[cidx] && rip == xnu_pf_last_rip[cidx] &&
		    esr == xnu_pf_last_esr[cidx] && (now_tsc - xnu_pf_last_tsc[cidx]) < 2000000ULL) {
			if (++xnu_pf_repeat[cidx] >= 64) {
				logkv("xnu: REPEAT #PF LOOP far", far);
				logkv("xnu: REPEAT #PF LOOP rip", rip);
				logkv("xnu: REPEAT #PF LOOP err", esr);
				logkv("xnu: REPEAT #PF LOOP cpu", (u64_t)cidx);
				goto fatal_fault;
			}
		} else {
			xnu_pf_last_far[cidx] = far;
			xnu_pf_last_rip[cidx] = rip;
			xnu_pf_last_esr[cidx] = esr;
			xnu_pf_repeat[cidx] = 0;
		}
		xnu_pf_last_tsc[cidx] = now_tsc;
		if (a_pf_tramp && pf_busy && !(esr & (0x10UL | (1UL << 63))) &&
		    rip >= img.vmlow && rip < img.vmhigh &&
		    ((far >= XNU_HIGH_BASE && far < 0xffffffffff000000ULL) || far < 0x0000800000000000ULL) &&
		    *pf_busy == 0) {
			*pf_busy = 1;
			((volatile u64_t *)a_pf_rip)[cidx] = rip;
			((volatile u64_t *)a_pf_far)[cidx] = far;
			((volatile u64_t *)a_pf_err)[cidx] = esr;
			fki_regs_set_pc(regs, a_pf_tramp);
			return 0;
		}
	}

fatal_fault:
	logkv("xnu: FAULT far", far);
	logkv("xnu: FAULT err", esr);
	logkv("xnu: FAULT rip", rip);
	logkv("xnu: FAULT rsp", rsp);
	if (rsp >= 0xffff800000000000ULL && (rsp & 7) == 0) {
		unsigned long *sp = (unsigned long *)rsp;
		unsigned long page_end = (rsp & ~0xfffUL) + 0x1000UL;
		int printed = 0;
		for (int i = 0; i < 128 && printed < 16 && (unsigned long)&sp[i + 1] <= page_end; i++) {
			if (sp[i] >= img.vmlow && sp[i] < img.vmhigh) {
				logkv("xnu: FAULT sp_off", (unsigned long)i * 8);
				logkv("xnu: FAULT bt", sp[i]);
				printed++;
			}
		}
	}
	__atomic_store_n(&xnu_aborted, 1, __ATOMIC_RELEASE);
	for (int ci = 0; ci < xnu_active_ncpus; ci++) {
		__atomic_store_n(&xnu_cpu_states[ci].start_flag, 1UL, __ATOMIC_RELEASE);
		if (xnu_cpu_states[ci].kthread)
			fki_thread_wake(xnu_cpu_states[ci].kthread);
		fki_dom_kick_cpu(xnu_dom, xnu_cpu_states[ci].linux_cpu);
	}
	fki_regs_set_pc(regs, (unsigned long)xnu_world_fault_abort);
	return 0;
}

static void xnu_abort_all(void)
{
	__atomic_store_n(&xnu_aborted, 1, __ATOMIC_RELEASE);
	for (int i = 0; i < xnu_active_ncpus; i++) {
		__atomic_store_n(&xnu_cpu_states[i].start_flag, 1UL, __ATOMIC_RELEASE);
		if (xnu_cpu_states[i].kthread)
			fki_thread_wake(xnu_cpu_states[i].kthread);
		fki_dom_kick_cpu(xnu_dom, xnu_cpu_states[i].linux_cpu);
	}
	if (xnu_run_thread)
		fki_dom_kick_cpu(xnu_dom, cpu);
}

static u64_t xnu_last_yield_tsc[XNU_MAX_CPUS];

static void xnu_maybe_yield(void)
{
	struct xnu_cpu_state *st = xnu_cur_cpu();
	int idx = st ? (st->xnu_cpu_idx & (XNU_MAX_CPUS - 1)) : 0;
	fki_u64 now = fki_counter();
	fki_u64 thresh = fki_counter_frequency() / 2000ULL; /* ~0.5 ms */

	if (thresh < 200000ULL)
		thresh = 200000ULL;
	if (now - xnu_last_yield_tsc[idx] >= thresh) {
		xnu_last_yield_tsc[idx] = now;
		fki_yield();
		refresh_tss_sp0();
	}
}

long xnu_hook(unsigned long stage, unsigned long a1, unsigned long a2)
{
	if (stage != LINUX64_CALL_KPRINTF && __atomic_load_n(&xnu_aborted, __ATOMIC_ACQUIRE))
		return 1;
	if (!__atomic_load_n(&xnu_aborted, __ATOMIC_ACQUIRE) &&
	    stage != LINUX64_CALL_IDLE && stage != LINUX64_CALL_PREEMPTED &&
	    stage != LINUX64_CALL_PANIC && stage != LINUX64_CALL_HALT &&
	    stage != LINUX64_CALL_ASSERT) {
		xnu_maybe_yield();
		if (async && (fki_thread_should_stop() || __atomic_load_n(&xnu_aborted, __ATOMIC_ACQUIRE)))
			return 1;
	}
	switch (stage) {
	case LINUX64_CALL_KPRINTF:
		if (a1) {
			const char *s = (const char *)a1;
			unsigned long len = x_strlen(s);
			fki_log(s, len);
			chan0_line(s, len);
		}
		return 0;
	case LINUX64_CALL_CONSOLE_WRITE:
		if (a1 && a2) {
			if (xnu_chan1_open) {
				xnu_con_lock();
				xnu_console_write_mux((const char *)a1, a2);
				xnu_con_unlock();
			} else {
				fki_log((const char *)a1, a2);
				xnu_con_lock();
				fki_dom_chan_write(xnu_dom, 0, (const char *)a1, a2);
				xnu_con_unlock();
			}
		}
		return 0;
	case LINUX64_CALL_CONSOLE_READ:
		if (a1) {
			struct linux64_buf_req *req = (struct linux64_buf_req *)a1;
			long n = 0;
			if (xnu_chan1_open)
				n = fki_dom_chan_read(xnu_dom, 1, (void *)(unsigned long)req->buf, (unsigned long)req->len);
			if (n <= 0)
				n = fki_dom_chan_read(xnu_dom, 0, (void *)(unsigned long)req->buf, (unsigned long)req->len);
			req->result = n;
		}
		return 0;
	case LINUX64_CALL_RAMDISK_SIZE:
		if (a1)
			*(u64_t *)a1 = (u64_t)rd_size;
		return 0;
	case LINUX64_CALL_RAMDISK_RW:
		if (a1) {
			struct linux64_rw_req *req = (struct linux64_rw_req *)a1;
			if (!rd_data || req->write || req->off >= rd_size) {
				req->result = (!rd_data || req->write) ? -5 : 0;
			} else {
				unsigned long n = (unsigned long)req->len;
				if (n > rd_size - (unsigned long)req->off)
					n = rd_size - (unsigned long)req->off;
				x_memcpy(req->buf, (const unsigned char *)rd_data + req->off, n);
				req->result = (long long)n;
			}
		}
		return 0;
	case LINUX64_CALL_DISK_SIZE:
		if (a1)
			*(u64_t *)a1 = (u64_t)disk_bytes;
		return 0;
	case LINUX64_CALL_DISK_RW:
		if (a1) {
			struct linux64_rw_req *req = (struct linux64_rw_req *)a1;
			if (!disk_file) {
				req->result = -6; /* -ENXIO */
			} else {
				req->result = fki_file_rw(disk_file, (int)req->write, req->buf,
							  (unsigned long)req->len, req->off);
				refresh_tss_sp0();
			}
		}
		return 0;
	case LINUX64_CALL_DISK_SYNC:
		if (a1) {
			if (!disk_file) {
				*(long long *)a1 = -6;
			} else if (disk_nosync) {
				*(long long *)a1 = 0;
			} else {
				*(long long *)a1 = fki_file_sync(disk_file);
				refresh_tss_sp0();
			}
		}
		return 0;
	case LINUX64_CALL_KEYSTORE_RW:
		if (a1) {
			struct linux64_rw_req *req = (struct linux64_rw_req *)a1;
			if (!ks_file) {
				req->result = -6;
			} else {
				req->result = fki_file_rw(ks_file, (int)req->write, req->buf,
							  (unsigned long)req->len, req->off);
				refresh_tss_sp0();
			}
		}
		return 0;
	case LINUX64_CALL_INPUT_READ:
		if (a1) {
			struct linux64_buf_req *req = (struct linux64_buf_req *)a1;
			unsigned long want = (unsigned long)req->len & ~7UL;
			long n = want ? fki_dom_input_read(xnu_dom, req->buf, want) : 0;
			if (n == 0 && input_file && want) {
				n = fki_file_rw(input_file, 0, req->buf, want, input_pos);
				refresh_tss_sp0();
				if (n > 0) {
					n &= ~7L;
					input_pos += (fki_u64)n;
				}
			}
			req->result = n;
		}
		return 0;
	case LINUX64_CALL_NET_SEND:
		if (a1) {
			struct linux64_buf_req *req = (struct linux64_buf_req *)a1;
			req->result = fki_dom_net_send(xnu_dom, req->buf, (unsigned long)req->len);
		}
		return 0;
	case LINUX64_CALL_NET_RECV:
		if (a1) {
			struct linux64_buf_req *req = (struct linux64_buf_req *)a1;
			req->result = fki_dom_net_recv(xnu_dom, req->buf, (unsigned long)req->len);
		}
		return 0;
	case LINUX64_CALL_HOSTCALL:
		if (a1) {
			struct linux64_hostcall_req *req = (struct linux64_hostcall_req *)a1;
			req->result = fki_dom_hostcall(xnu_dom, req->req, (unsigned long)req->len,
						       req->reply, (unsigned long)req->max);
			refresh_tss_sp0();
		}
		return 0;
	case LINUX64_CALL_IDLE: {
		fki_u64 ns = a1 ? (fki_u64)a1 : 4000000ULL;
		fki_u64 freq = fki_counter_frequency();
		fki_u64 ticks = (ns > 1000000000ULL) ? freq : (ns * (freq / 1000000ULL)) / 1000ULL;
		if (async && (fki_thread_should_stop() || __atomic_load_n(&xnu_aborted, __ATOMIC_ACQUIRE)))
			return 1;
		fki_dom_idle_until(xnu_dom, fki_counter() + ticks, ns, (const volatile unsigned int *)a2);
		refresh_tss_sp0();
		if (async && (fki_thread_should_stop() || __atomic_load_n(&xnu_aborted, __ATOMIC_ACQUIRE)))
			return 1;
		return 0;
	}
	case LINUX64_CALL_PREEMPTED:
		if (async && (fki_thread_should_stop() || __atomic_load_n(&xnu_aborted, __ATOMIC_ACQUIRE)))
			return 1;
		fki_yield();
		refresh_tss_sp0();
		if (async && (fki_thread_should_stop() || __atomic_load_n(&xnu_aborted, __ATOMIC_ACQUIRE)))
			return 1;
		return 0;
	case LINUX64_CALL_MEM_ALLOC: {
		struct xnu_fki_mem_alloc_req *req = (struct xnu_fki_mem_alloc_req *)a1;
		unsigned int max_n, got = 0;
		if (!dyn_ram || !req)
			return 0;
		max_n = req->want_chunks;
		if (max_n > 16) max_n = 16;
		xnu_dyn_lock();
		while (got < max_n) {
			u64_t pa = 0;
			if (xnu_dyn_alloc_chunk_locked(0, &pa) != 0)
				break;
			req->chunks_pa[got++] = pa;
		}
		xnu_dyn_unlock();
		req->got_chunks = got;
		return 0; /* MUST return 0: xnu_world_upcall aborts on non-zero! */
	}
	case LINUX64_CALL_MEM_FREE_PAGES: {
		struct xnu_fki_mem_free_req *req = (struct xnu_fki_mem_free_req *)a1;
		unsigned int cnt;
		unsigned long freed = 0;
		if (!dyn_ram || !req)
			return 0;
		cnt = req->count;
		if (cnt > 256) cnt = 256;
		xnu_dyn_lock();
		freed = xnu_dyn_free_pages_locked((u64_t *)req->pages_pa, cnt);
		xnu_dyn_unlock();
		req->freed = (unsigned int)freed;
		return 0; /* MUST return 0: xnu_world_upcall aborts on non-zero! */
	}
	case LINUX64_CALL_PML4_UPPER_COPY:
		if (a1)
			fki_pml4_copy_upper((void *)a1);
		return 0;
	case LINUX64_CALL_TSS_SP0_PTR:
		if (a1)
			*(u64_t *)a1 = (u64_t)(unsigned long)fki_tss_sp0_ptr();
		return 0;
	case LINUX64_CALL_LINUX_RSP:
		if (a1) {
			struct xnu_cpu_state *st = xnu_cur_cpu();
			*(u64_t *)a1 = st ? (u64_t)st->w.linux_regs[6] : 0ULL;
		}
		return 0;
	case LINUX64_CALL_WALLCLOCK:
		if (a1) {
			fki_u64 *out = (fki_u64 *)a1;
			fki_realtime(&out[0], &out[1]);
		}
		return 0;
	case LINUX64_CALL_RANDOM:
		if (a1 && a2)
			fki_random((void *)a1, a2);
		return 0;
	case LINUX64_CALL_CPU_START: {
		unsigned long slot = a1;
		unsigned long cdp = a2;
		if (slot >= 1 && slot < (unsigned long)xnu_active_ncpus && xnu_cpu_states[slot].kthread) {
			struct xnu_cpu_state *ap = &xnu_cpu_states[slot];
			ap->start_cdp = cdp;
			ap->w.xnu_fs_base = cdp;
			__atomic_store_n(&ap->start_flag, 1UL, __ATOMIC_RELEASE);
			fki_thread_wake(ap->kthread);
		} else {
			logkv("xnu: CPU_START invalid slot", slot);
		}
		return 0;
	}
	case LINUX64_CALL_IPI: {
		unsigned long target = a1;
		if (target < (unsigned long)xnu_active_ncpus)
			fki_dom_kick_cpu(xnu_dom, xnu_cpu_states[target].linux_cpu);
		return 0;
	}
	case LINUX64_CALL_USER_ENTER:
		logkv("xnu: USER_ENTER rip", a1);
		return 0;
	case LINUX64_CALL_ASSERT:
		logs("xnu: ASSERT FAILED");
		if (a1) {
			struct linux64_assert_info *ai = (struct linux64_assert_info *)a1;
			if (ai->file)
				chan0_line((const char *)(unsigned long)ai->file, x_strlen((const char *)(unsigned long)ai->file));
			if (ai->expr)
				chan0_line((const char *)(unsigned long)ai->expr, x_strlen((const char *)(unsigned long)ai->expr));
			logkv("xnu: assert line", ai->line);
		}
		return 1;
	case LINUX64_CALL_PANIC:
		logs("xnu: PANIC");
		if (a1) {
			const char *s = (const char *)a1;
			unsigned long len = x_strlen(s);
			fki_log(s, len);
			chan0_line(s, len);
		}
		logkv("xnu: panic caller", a2);
		xnu_abort_all();
		return 1;
	case LINUX64_CALL_HALT:
		logs("xnu: HALT (clean early boot stop)");
		chan0_line("[xnu-ko: HALT]", 14);
		xnu_abort_all();
		return 1;
	default:
		logkv("xnu: unhandled upcall", stage);
		return 1;
	}
}

/* ---- Mode 1: smoke test calling real XNU x86_64 functions in the high-VA window ---- */
typedef unsigned long (*strlen_fn)(const char *);
typedef unsigned int (*crc32_fn)(unsigned int, const void *, unsigned long);

struct m1_args {
	u64_t version_va;
	u64_t strlen_va;
	u64_t crc32_va;
	unsigned long len;
	unsigned int crc;
};

static long m1_trampoline(unsigned long arg)
{
	struct m1_args *a = (struct m1_args *)arg;
	a->len = ((strlen_fn)a->strlen_va)((const char *)a->version_va);
	if (a->crc32_va)
		a->crc = ((crc32_fn)a->crc32_va)(0, (const void *)a->version_va, a->len);
	return 0;
}

static int run_m1(void)
{
	struct m1_args a = {};
	long aborted;

	a.version_va = macho_sym(&img, "_version");
	a.strlen_va = macho_sym(&img, "_strlen");
	a.crc32_va = macho_sym(&img, "_crc32");
	logkv("xnu: _version", a.version_va);
	logkv("xnu: _strlen", a.strlen_va);
	logkv("xnu: _crc32", a.crc32_va);
	if (!a.version_va || !a.strlen_va) {
		logs("xnu: required symbols missing");
		return -2;
	}
	aborted = xnu_world_call((unsigned long)m1_trampoline, (unsigned long)&a);
	if (aborted) {
		logs("xnu: M1 aborted by fault/hook");
		return -14;
	}
	logs("xnu: XNU x86_64 code ran inside Linux! XNU version string:");
	fki_log((const char *)a.version_va, a.len);
	chan0_line((const char *)a.version_va, a.len);
	logkv("xnu: strlen(version) computed by XNU", a.len);
	logkv("xnu: crc32(version) computed by XNU", a.crc);
	return 0;
}

/* ---- Mode 2: boot into x86_64 XNU _vstart() -> _i386_init() ---- */
struct xnu_efi_mem_range {
	u32_t Type;
	u32_t Pad;
	u64_t PhysicalStart;
	u64_t VirtualStart;
	u64_t NumberOfPages;
	u64_t Attribute;
};

struct xnu_boot_video_v1 {
	u32_t v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth;
};

struct xnu_boot_video {
	u32_t v_display, v_rowBytes, v_width, v_height, v_depth;
	unsigned char v_rotate;
	unsigned char v_resv_byte[3];
	u32_t v_resv[6];
	u64_t v_baseAddr;
};

struct xnu_x86_boot_args {
	unsigned short Revision;
	unsigned short Version;
	unsigned char efiMode;
	unsigned char debugMode;
	unsigned short flags;
	char CommandLine[1024];
	u32_t MemoryMap;
	u32_t MemoryMapSize;
	u32_t MemoryMapDescriptorSize;
	u32_t MemoryMapDescriptorVersion;
	struct xnu_boot_video_v1 VideoV1;
	u32_t deviceTreeP;
	u32_t deviceTreeLength;
	u32_t kaddr;
	u32_t ksize;
	u32_t efiRuntimeServicesPageStart;
	u32_t efiRuntimeServicesPageCount;
	u64_t efiRuntimeServicesVirtualPageStart;
	u32_t efiSystemTable;
	u32_t kslide;
	u32_t performanceDataStart;
	u32_t performanceDataSize;
	u32_t keyStoreDataStart;
	u32_t keyStoreDataSize;
	u64_t bootMemStart;
	u64_t bootMemSize;
	u64_t PhysicalMemorySize;
	u64_t FSBFrequency;
	u64_t pciConfigSpaceBaseAddress;
	u32_t pciConfigSpaceStartBusNumber;
	u32_t pciConfigSpaceEndBusNumber;
	u32_t csrActiveConfig;
	u32_t csrCapabilities;
	u32_t boot_SMC_plimit;
	unsigned short bootProgressMeterStart;
	unsigned short bootProgressMeterEnd;
	struct xnu_boot_video Video;
	u32_t apfsDataStart;
	u32_t apfsDataSize;
	u64_t KC_hdrs_vaddr;
	u64_t arvRootHashStart;
	u64_t arvRootHashSize;
	u64_t arvManifestStart;
	u64_t arvManifestSize;
	u64_t bsARVRootHashStart;
	u64_t bsARVRootHashSize;
	u64_t bsARVManifestStart;
	u64_t bsARVManifestSize;
	u32_t __reserved4[692];
};
_Static_assert(sizeof(struct xnu_x86_boot_args) == 4096, "xnu_x86_boot_args must be 4096 bytes");

static void build_adt(void *buf, unsigned long cap, unsigned long *out_len,
		      u64_t tc_pa, u64_t tc_sz)
{
	struct adt a;
	unsigned char seed[64];
	unsigned char zero48[48] = {};
	u32_t chosen_props = 17;
	u32_t mmap_props = 1;
	int have_root_uuid = (root_uuid && x_strlen(root_uuid) == 36);

	if (have_root_uuid)
		chosen_props += 2; /* boot-uuid + root-matching */
	if (preboot_uuid && preboot_uuid[0])
		chosen_props++;
	if (tc_pa && tc_sz)
		mmap_props++;

	fki_random(seed, sizeof(seed));
	adt_init(&a, buf, cap);

	/* Root node /: 3 props, 4 children (/chosen, /efi, /defaults, /product) */
	adt_node(&a, 3, 4);
	adt_prop_str(&a, "name", "device-tree");
	adt_prop_str(&a, "model", "Macmini8,1");
	adt_prop_str(&a, "compatible", "Macmini8,1");

	/* /chosen: 3 children (memory-map, manifest-properties, asmb) */
	adt_node(&a, chosen_props, 3);
	adt_prop_str(&a, "name", "chosen");
	adt_prop(&a, "random-seed", seed, sizeof(seed));
	adt_prop_u64(&a, "dram-base", xnu_boot_chunks[0].pa);
	adt_prop_u64(&a, "dram-size", ((u64_t)xnu_boot_chunks_cnt << 21) + ((u64_t)xnu_dyn_meta->cur_dyn_pages << 12));
	adt_prop_str(&a, "firmware-version", "xnulinux-x86_64");
	adt_prop_u32(&a, "debug-enabled", 1);
	adt_prop(&a, "boot-manifest-hash", zero48, sizeof(zero48));
	adt_prop_str(&a, "crypto-hash-method", "sha2-384");
	adt_prop_u32(&a, "chip-id", 0xfe00);
	adt_prop_u32(&a, "board-id", 0x20);
	adt_prop_u64(&a, "unique-chip-id", 0x0000584e554c4e58ULL);
	adt_prop_u32(&a, "chip-epoch", 0);
	adt_prop_u32(&a, "security-domain", 1);
	adt_prop_u32(&a, "certificate-production-status", 0);
	adt_prop_u32(&a, "certificate-security-mode", 0);
	adt_prop_u32(&a, "effective-production-status-ap", 0);
	adt_prop_u32(&a, "effective-security-mode-ap", 0);
	if (have_root_uuid) {
		static const char pre[] = "<dict><key>IOProviderClass</key><string>IOMedia</string><key>IOPropertyMatch</key><dict><key>UUID</key><string>";
		static const char suf[] = "</string></dict></dict>";
		char rm[sizeof(pre) + 36 + sizeof(suf)];
		x_memcpy(rm, pre, sizeof(pre) - 1);
		x_memcpy(rm + sizeof(pre) - 1, root_uuid, 36);
		x_memcpy(rm + sizeof(pre) - 1 + 36, suf, sizeof(suf));
		adt_prop_str(&a, "boot-uuid", root_uuid);
		adt_prop_str(&a, "root-matching", rm);
	}
	if (preboot_uuid && preboot_uuid[0])
		adt_prop_str(&a, "apfs-preboot-uuid", preboot_uuid);

	/* /chosen/memory-map */
	adt_node(&a, mmap_props, 0);
	adt_prop_str(&a, "name", "memory-map");
	if (tc_pa && tc_sz) {
		u64_t tc[2] = { tc_pa, tc_sz };
		adt_prop(&a, "TrustCache", tc, sizeof(tc));
	}

	/* /chosen/manifest-properties */
	adt_node(&a, 1, 0);
	adt_prop_str(&a, "name", "manifest-properties");

	/* /chosen/asmb */
	adt_node(&a, 3, 0);
	adt_prop_str(&a, "name", "asmb");
	adt_prop_u64(&a, "lp-sip0", 0xfff);
	adt_prop_u32(&a, "lp-sip1", 1);

	/* /efi -> /efi/platform (x86_64 EFI platform identity) */
	adt_node(&a, 1, 1);
	adt_prop_str(&a, "name", "efi");
	adt_node(&a, 4, 0);
	adt_prop_str(&a, "name", "platform");
	adt_prop_str(&a, "Model", "Macmini8,1");
	adt_prop_str(&a, "SystemSerialNumber", "C07XNULINUX1");
	adt_prop_u64(&a, "FSBFrequency", 100000000ULL);

	/* /defaults */
	adt_node(&a, 1, 0);
	adt_prop_str(&a, "name", "defaults");

	/* /product */
	adt_node(&a, 4, 0);
	adt_prop_str(&a, "name", "product");
	adt_prop_str(&a, "sub-product-type", "Macmini8,1");
	adt_prop_str(&a, "unique-model", "Macmini8,1");
	adt_prop_str(&a, "product-name", "xnulinux");

	*out_len = adt_size(&a);
}

static int run_m2(void)
{
	u64_t a_vstart = macho_sym(&img, "_vstart");
	u64_t a_hook = macho_sym(&img, "_linux64_hook");
	u64_t a_pbase = macho_sym(&img, "_linux64_phys_base");
	u64_t a_rsize = macho_sym(&img, "_linux64_ram_size");
	u64_t a_tsc = macho_sym(&img, "_linux64_tsc_freq");
	u64_t a_l1va = macho_sym(&img, "_linux64_l1_va");
	u64_t a_l1pa = macho_sym(&img, "_linux64_l1_pa");
	u64_t data_off = ((img.vmhigh - XNU_HIGH_BASE) + 0x1fffffULL) & ~0x1fffffULL;
	u64_t fb_off = data_off + 0x30000ULL;
	u64_t reserved_end;
	struct xnu_x86_boot_args *ba = (struct xnu_x86_boot_args *)(XNU_HIGH_BASE + data_off);
	struct xnu_efi_mem_range *mmap = (struct xnu_efi_mem_range *)(XNU_HIGH_BASE + data_off + 0x2000);
	void *dt_va = (void *)(XNU_HIGH_BASE + data_off + 0x8000);
	unsigned long dt_len = 0;
	unsigned long cmdlen;
	long rc;

	logkv("xnu: _vstart", a_vstart);
	logkv("xnu: _linux64_hook", a_hook);
	if (!a_vstart || !a_hook) {
		logs("xnu: _vstart or _linux64_hook missing (is LINUX64 patch applied?)");
		return -2;
	}

	*(u64_t *)a_hook = (u64_t)(unsigned long)xnu_world_upcall;
	if (a_pbase) *(u64_t *)a_pbase = xnu_boot_chunks[0].pa;
	if (a_rsize) *(u64_t *)a_rsize = ((u64_t)xnu_boot_chunks_cnt << 21) + ((u64_t)xnu_dyn_meta->cur_dyn_pages << 12);
	if (a_tsc) *(u64_t *)a_tsc = fki_counter_frequency();
	if (a_l1va) *(u64_t *)a_l1va = (u64_t)(unsigned long)window_l1;
	if (a_l1pa) *(u64_t *)a_l1pa = window_l1_pa;

	a_pf_tramp = macho_sym(&img, "_linux64_kernel_pf_tramp");
	a_pf_rip   = macho_sym(&img, "_linux64_pf_rip");
	a_pf_far   = macho_sym(&img, "_linux64_pf_far");
	a_pf_err   = macho_sym(&img, "_linux64_pf_err");
	a_pf_busy  = macho_sym(&img, "_linux64_pf_busy");
	if (a_pf_busy) {
		for (int c = 0; c < XNU_MAX_CPUS; c++)
			((volatile u64_t *)a_pf_busy)[c] = 0;
	}
	a_tss_sp0_ptr = macho_sym(&img, "_linux64_tss_sp0_ptr");
	a_slave_entry = macho_sym(&img, "_linux64_slave_entry");
	logkv("xnu: _linux64_slave_entry", a_slave_entry);
	refresh_tss_sp0();

	u64_t tc_pa = 0, tc_sz = 0;

	fb_linux_va = 0;
	fb_va = 0;
	fb_pa = 0;
	fb_bytes = 0;
	if (fb_width > 0 && fb_height > 0) {
		fki_u64 iv_pa = 0;
		void *iv_va = 0;
		fb_bytes = (u64_t)fb_width * (u64_t)fb_height * 4ULL;
		u64_t fb_sz = (fb_bytes + 4095ULL) & ~4095ULL;
		if (fb_sz <= 0x01000000ULL &&
		    fki_ivshmem_slice(0x0A000000UL, (unsigned long)fb_sz, &iv_pa, &iv_va) == 0) {
			fb_linux_va = iv_va;
			fb_va = (u64_t)(unsigned long)iv_va;
			fb_pa = (u64_t)iv_pa;
			reserved_end = fb_off;
			logs("xnu: linear framebuffer backed by IVSHMEM zero-copy host RAM!");
		} else {
			if (fki_contig_alloc((unsigned long)fb_sz, &xnu_fb_mem) == 0) {
				fb_linux_va = xnu_fb_mem.va;
				fb_va = (u64_t)(unsigned long)xnu_fb_mem.va;
				fb_pa = (u64_t)xnu_fb_mem.pa;
			}
			reserved_end = fb_off;
		}
		u32_t *px = (u32_t *)fb_linux_va;
		for (u64_t i = 0; i < fb_bytes / 4; i++)
			px[i] = 0xff1a1d24U; /* dark slate BGRA */
		logkv("xnu: framebuffer pa", fb_pa);
		logkv("xnu: framebuffer bytes", fb_bytes);
	} else {
		reserved_end = fb_off;
	}

	if (tc_data && tc_size) {
		u64_t tc_off = reserved_end;
		tc_sz = (tc_size + 0xfffULL) & ~0xfffULL;
		if ((tc_off & 0x1fffffULL) + tc_sz > 0x200000ULL)
			tc_off = (tc_off + 0x1fffffULL) & ~0x1fffffULL;
		x_memcpy((void *)(XNU_HIGH_BASE + tc_off), tc_data, tc_size);
		tc_pa = xnu_boot_chunks[tc_off >> 21].pa + (tc_off & 0x1fffffULL);
		reserved_end = (tc_off + tc_sz + 0xffffULL) & ~0xffffULL;
		logkv("xnu: trustcache pa", tc_pa);
		logkv("xnu: trustcache size", tc_sz);
	}

	build_adt(dt_va, 0x20000, &dt_len, tc_pa, tc_sz);

	/* Multi-chunk EFI memory map using real non-contiguous host physical addresses (ZERO CMA!) */
	unsigned int nmmap = 0;
	{
		u64_t boot_total = (u64_t)xnu_boot_chunks_cnt << 21;
		unsigned int ci;
		/* Emit kEfiLoaderData descriptors for [0 .. boot_total) split per 2 MiB boot chunk */
		for (ci = 0; ci < xnu_boot_chunks_cnt && nmmap < 500; ci++) {
			mmap[nmmap].Type = 2; /* kEfiLoaderData */
			mmap[nmmap].PhysicalStart = xnu_boot_chunks[ci].pa;
			mmap[nmmap].VirtualStart = XNU_HIGH_BASE + ((u64_t)ci << 21);
			mmap[nmmap].NumberOfPages = 512;
			mmap[nmmap].Attribute = 0xf;
			nmmap++;
		}
		/* Emit kEfiConventionalMemory descriptors for all initial dynamic 2 MiB chunks */
		for (ci = 0; ci < XNU_DYN_MAX_CHUNKS && nmmap < 500; ci++) {
			if (!xnu_dyn_recs[ci].in_use || !xnu_dyn_recs[ci].init_free)
				continue;
			/* Coalesce with previous descriptor if physically adjacent */
			if (nmmap > 0 && mmap[nmmap - 1].Type == 7 &&
			    mmap[nmmap - 1].PhysicalStart + (mmap[nmmap - 1].NumberOfPages << 12) == xnu_dyn_recs[ci].pa) {
				mmap[nmmap - 1].NumberOfPages += 512;
			} else {
				mmap[nmmap].Type = 7; /* kEfiConventionalMemory */
				mmap[nmmap].PhysicalStart = xnu_dyn_recs[ci].pa;
				mmap[nmmap].VirtualStart = 0;
				mmap[nmmap].NumberOfPages = 512;
				mmap[nmmap].Attribute = 0xf;
				nmmap++;
			}
		}
		(void)boot_total;
	}

	ba->Revision = (img.filetype == MH_FILESET) ? 1 : 0;
	ba->Version = 2;
	ba->efiMode = 64;
	ba->debugMode = 0;
	ba->flags = 0;
	cmdlen = x_strlen(bootargs);
	if (cmdlen >= sizeof(ba->CommandLine))
		cmdlen = sizeof(ba->CommandLine) - 1;
	x_memcpy(ba->CommandLine, bootargs, cmdlen);
	ba->CommandLine[cmdlen] = 0;
	ba->MemoryMap = (u32_t)(data_off + 0x2000);
	ba->MemoryMapSize = (u32_t)(nmmap * sizeof(*mmap));
	ba->MemoryMapDescriptorSize = (u32_t)sizeof(*mmap);
	ba->MemoryMapDescriptorVersion = 1;
	ba->deviceTreeP = (u32_t)(data_off + 0x8000);
	ba->deviceTreeLength = (u32_t)dt_len;
	ba->kaddr = (u32_t)(img.vmlow - XNU_HIGH_BASE);
	ba->ksize = (u32_t)(reserved_end - (img.vmlow - XNU_HIGH_BASE));
	ba->PhysicalMemorySize = ((u64_t)xnu_boot_chunks_cnt << 21) + ((u64_t)xnu_dyn_meta->cur_dyn_pages << 12);
	ba->FSBFrequency = 100000000ULL;
	/* kBootArgsFlagCSRActiveConfig (1<<3) | kBootArgsFlagCSRConfigMode (1<<4) | kBootArgsFlagCSRBoot (1<<5) */
	ba->flags |= (1U << 3) | (1U << 4) | (1U << 5);
	ba->csrActiveConfig = 0xfffU;
	ba->csrCapabilities = 0xfffU;
	if (img.filetype == MH_FILESET)
		ba->KC_hdrs_vaddr = (img.kc_hdr_va ? img.kc_hdr_va : img.vmlow) - XNU_HIGH_BASE;

	if (fb_bytes) {
		ba->Video.v_baseAddr = fb_pa;
		ba->Video.v_display = 1;
		ba->Video.v_rowBytes = (u32_t)fb_width * 4U;
		ba->Video.v_width = (u32_t)fb_width;
		ba->Video.v_height = (u32_t)fb_height;
		ba->Video.v_depth = 32;
		ba->VideoV1.v_baseAddr = (u32_t)fb_pa;
		ba->VideoV1.v_display = 1;
		ba->VideoV1.v_rowBytes = (u32_t)fb_width * 4U;
		ba->VideoV1.v_width = (u32_t)fb_width;
		ba->VideoV1.v_height = (u32_t)fb_height;
		ba->VideoV1.v_depth = 32;
		fki_dom_fb_register(xnu_dom, "fki-xnu-fb", fb_pa, (unsigned long)fb_bytes,
				    (unsigned int)fb_width, (unsigned int)fb_height,
				    (unsigned int)fb_width * 4U, 32U);
		if (fki_dom_winsurf_register(xnu_dom, "fki-xnu-winsurf", 64UL << 20) == 0)
			xnu_winsurf_va = fki_dom_winsurf_va(xnu_dom, &xnu_winsurf_bytes);
	}

	if (fb_bytes && fb_dump && fb_dump[0]) {
		fki_u64 fsz = 0;
		fb_file = fki_file_open(fb_dump, 1, &fsz);
		if (fb_file)
			fb_thread = fki_thread_start(fb_dump_fn, 0, 0, "xnu-fb");
	}

	logs("xnu: entering Tahoe x86_64 _vstart()...");
	rc = xnu_world_call(a_vstart, (unsigned long)ba);
	logkv("xnu: _vstart() returned/halted with rc", (u64_t)rc);

	if (fb_thread) {
		fki_thread_stop(fb_thread);
		fb_thread = 0;
	}
	if (fb_file) {
		fki_file_close(fb_file);
		fb_file = 0;
	}
	return 0;
}

static void xnu_cleanup_all(void)
{
	if (xnu_dom) {
		fki_dom_winsurf_unregister(xnu_dom);
		xnu_winsurf_va = NULL;
		xnu_winsurf_bytes = 0;
		fki_dom_fb_unregister(xnu_dom);
		fki_dom_input_unregister(xnu_dom);
	}
	if (xnu_resources_live) {
		fki_dom_fault_unregister(xnu_dom);
		if (xnu_chan0_open) {
			fki_dom_chan_close(xnu_dom, 0);
			xnu_chan0_open = 0;
		}
		if (xnu_chan1_open) {
			fki_dom_chan_close(xnu_dom, 1);
			xnu_chan1_open = 0;
		}
		xnu_window_teardown();
		xnu_resources_live = 0;
	}
	if (input_file) { fki_file_close(input_file); input_file = 0; }
	if (ks_file) { fki_file_close(ks_file); ks_file = 0; }
	if (disk_file) { fki_file_close(disk_file); disk_file = 0; disk_bytes = 0; }
	if (tc_blob) {
		fki_blob_put(tc_blob);
		tc_blob = 0; tc_data = 0; tc_size = 0;
	}
	if (rd_blob) {
		fki_blob_put(rd_blob);
		rd_blob = 0; rd_data = 0; rd_size = 0;
	}
	if (blob) {
		fki_blob_put(blob);
		blob = 0;
	}
}

static int xnu_ap_fn(void *arg)
{
	struct xnu_cpu_state *st = (struct xnu_cpu_state *)arg;
	int lcpu = fki_cpu_id();
	if (lcpu >= 0 && lcpu < 256)
		xnu_linux_to_cpu[lcpu] = st;

	fki_thread_wait(&st->start_flag);
	if (fki_thread_should_stop() || __atomic_load_n(&xnu_aborted, __ATOMIC_ACQUIRE) || !__atomic_load_n(&st->start_flag, __ATOMIC_ACQUIRE))
		return 0;
	if (!a_slave_entry || !st->start_cdp) {
		logs("xnu: AP missing slave_entry or cdp");
		return 0;
	}
	logkv("xnu: AP entering _linux64_slave_entry cpu", (u64_t)st->xnu_cpu_idx);
	st->active = 1;
	(void)xnu_world_call(a_slave_entry, st->start_cdp);
	st->active = 0;
	logkv("xnu: AP exited cpu", (u64_t)st->xnu_cpu_idx);
	return 0;
}

static int xnu_async_fn(void *arg)
{
	(void)arg;
	int lcpu = fki_cpu_id();
	if (lcpu >= 0 && lcpu < 256)
		xnu_linux_to_cpu[lcpu] = &xnu_cpu_states[0];
	xnu_cpu_states[0].active = 1;
	if (mode == 1)
		run_m1();
	else if (mode == 2)
		run_m2();
	xnu_cpu_states[0].active = 0;
	if (xnu_chan0_open) {
		fki_dom_chan_close(xnu_dom, 0);
		xnu_chan0_open = 0;
	}
	if (xnu_chan1_open) {
		fki_dom_chan_close(xnu_dom, 1);
		xnu_chan1_open = 0;
	}
	return 0;
}

static int __init xnu_init(void)
{
	const void *data = 0;
	unsigned long size = 0;
	int err;

	if (fki_version() != FKI_VERSION) {
		logs("xnu: FKI version mismatch");
		return -22;
	}
	xnu_dom = fki_domain_default();
	if (!xnu_dom) {
		logs("xnu: no default FKI domain");
		return -19;
	}
	err = fki_blob_get(image, &data, &size, &blob);
	if (err) {
		logkv("xnu: fki_blob_get failed", (u64_t)(long)err);
		return err;
	}
	if (ramdisk && ramdisk[0]) {
		err = fki_blob_get(ramdisk, &rd_data, &rd_size, &rd_blob);
		if (err) {
			logkv("xnu: ramdisk fki_blob_get failed", (u64_t)(long)err);
			fki_blob_put(blob);
			blob = 0;
			return err;
		}
		logkv("xnu: loaded ramdisk size", (u64_t)rd_size);
	}
	if (trustcache && trustcache[0]) {
		err = fki_blob_get(trustcache, &tc_data, &tc_size, &tc_blob);
		if (err) {
			logkv("xnu: trustcache fki_blob_get failed", (u64_t)(long)err);
			xnu_cleanup_all();
			return err;
		}
		logkv("xnu: loaded trustcache size", (u64_t)tc_size);
	}
	if (disk && disk[0]) {
		disk_file = fki_file_open(disk, 1, &disk_bytes);
		if (!disk_file) {
			logs("xnu: failed to open disk file");
			xnu_cleanup_all();
			return -2;
		}
		logkv("xnu: opened disk bytes", disk_bytes);
	}
	if (keystore && keystore[0]) {
		ks_file = fki_file_open(keystore, 1, &ks_bytes);
		if (ks_file)
			logkv("xnu: opened keystore bytes", ks_bytes);
	}
	if (input_in && input_in[0]) {
		fki_u64 isz = 0;
		input_file = fki_file_open(input_in, 0, &isz);
		input_pos = isz & ~7ULL;
	}

	err = macho_load(&img, data, size, ~0UL);
	if (err) {
		logkv("xnu: macho_load failed", (u64_t)(long)err);
		xnu_cleanup_all();
		return err;
	}
	logkv("xnu: Mach-O vmlow", img.vmlow);
	logkv("xnu: Mach-O vmhigh", img.vmhigh);
	logkv("xnu: Mach-O entry", img.entry);
	logkv("xnu: Mach-O filetype", img.filetype);

	if (img.vmlow < XNU_HIGH_BASE || img.vmhigh - XNU_HIGH_BASE > ((u64_t)XNU_BOOT_MAX_CHUNKS << 21)) {
		logs("xnu: kernel image outside configured high window");
		xnu_cleanup_all();
		return -12;
	}
	err = xnu_window_setup((unsigned long)ram_mb << 20, (unsigned long)(img.vmhigh - XNU_HIGH_BASE + 0x800000ULL));
	if (err) {
		xnu_cleanup_all();
		return err;
	}

	img.slide = 0;
	err = macho_copy(&img, (void *)img.vmlow);
	if (err) {
		logs("xnu: macho_copy failed");
		xnu_window_teardown();
		xnu_cleanup_all();
		return err;
	}
	fki_icache_flush(img.vmlow, img.vmhigh - img.vmlow);
	fki_dom_input_register(xnu_dom, "fki-xnu-input");
	fki_dom_chan_open(xnu_dom, 0);
	xnu_chan0_open = 1;
	xnu_mux_len = 0;
	xnu_mux_active = 0;
	if (fki_dom_chan_open(xnu_dom, 1) == 0)
		xnu_chan1_open = 1;
	err = fki_dom_fault_register(xnu_dom, XNU_HIGH_BASE, 0xffffffffff000000ULL, xnu_fault_handler);
	if (err) {
		logkv("xnu: fki_dom_fault_register failed", (u64_t)(long)err);
		fki_dom_chan_close(xnu_dom, 0);
		xnu_chan0_open = 0;
		xnu_window_teardown();
		xnu_cleanup_all();
		return err;
	}
	xnu_resources_live = 1;

	xnu_active_ncpus = ncpus;
	if (xnu_active_ncpus < 1) xnu_active_ncpus = 1;
	if (xnu_active_ncpus > XNU_MAX_CPUS) xnu_active_ncpus = XNU_MAX_CPUS;
	for (int i = 0; i < 256; i++)
		xnu_linux_to_cpu[i] = 0;
	for (int i = 0; i < XNU_MAX_CPUS; i++) {
		unsigned char *zp = (unsigned char *)&xnu_cpu_states[i];
		for (unsigned long z = 0; z < sizeof(xnu_cpu_states[i]); z++)
			zp[z] = 0;
		xnu_cpu_states[i].xnu_cpu_idx = i;
		xnu_cpu_states[i].linux_cpu = cpu + i;
		if (i < xnu_active_ncpus && (cpu + i) >= 0 && (cpu + i) < 256)
			xnu_linux_to_cpu[cpu + i] = &xnu_cpu_states[i];
	}
	{
		int cur_lcpu = fki_cpu_id();
		if (cur_lcpu >= 0 && cur_lcpu < 256 && !xnu_linux_to_cpu[cur_lcpu])
			xnu_linux_to_cpu[cur_lcpu] = &xnu_cpu_states[0];
	}

	__atomic_store_n(&xnu_aborted, 0, __ATOMIC_RELEASE);
	if (async) {
		for (int i = 1; i < xnu_active_ncpus; i++) {
			char tname[16];
			tname[0] = 'x'; tname[1] = 'n'; tname[2] = 'u'; tname[3] = '-';
			tname[4] = 'c'; tname[5] = 'p'; tname[6] = 'u'; tname[7] = (char)('0' + i);
			tname[8] = 0;
			xnu_cpu_states[i].kthread = fki_dom_thread_start(xnu_dom, xnu_ap_fn,
									 &xnu_cpu_states[i],
									 cpu + i, tname);
			if (!xnu_cpu_states[i].kthread) {
				logkv("xnu: failed to start AP thread", (u64_t)i);
				xnu_active_ncpus = i;
				break;
			}
		}
		xnu_run_thread = fki_dom_thread_start(xnu_dom, xnu_async_fn, 0, cpu, "xnu-cpu0");
		if (!xnu_run_thread) {
			logs("xnu: failed to start async thread");
			xnu_cleanup_all();
			return -12;
		}
		logkv("xnu: running asynchronously ncpus", (u64_t)xnu_active_ncpus);
		return 0;
	}

	if (mode == 1) {
		err = run_m1();
	} else if (mode == 2) {
		err = run_m2();
	} else {
		logs("xnu: unknown mode");
		err = -22;
	}

	xnu_cleanup_all();
	return err;
}

static void __exit xnu_exit(void)
{
	logs("xnu: exit begin");
	xnu_abort_all();
	for (int i = 1; i < xnu_active_ncpus; i++) {
		if (xnu_cpu_states[i].kthread) {
			logkv("xnu: stopping AP", (u64_t)i);
			__atomic_store_n(&xnu_cpu_states[i].start_flag, 1UL, __ATOMIC_RELEASE);
			fki_thread_wake(xnu_cpu_states[i].kthread);
			fki_dom_kick_cpu(xnu_dom, xnu_cpu_states[i].linux_cpu);
			fki_thread_stop(xnu_cpu_states[i].kthread);
			xnu_cpu_states[i].kthread = 0;
		}
	}
	if (xnu_run_thread) {
		logs("xnu: stopping cpu0");
		fki_dom_kick_cpu(xnu_dom, cpu);
		fki_thread_stop(xnu_run_thread);
		xnu_run_thread = 0;
	}
	logs("xnu: cleanup_all");
	xnu_cleanup_all();
	logs("xnu: exit done");
}

module_init(xnu_init);
module_exit(xnu_exit);
MODULE_LICENSE("Proprietary");
MODULE_DESCRIPTION("Hosted x86_64 XNU loader (APSL-2.0)");
