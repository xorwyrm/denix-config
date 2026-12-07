#include "../seamless/fki_seamless.h"
// SPDX-License-Identifier: GPL-2.0-only
/*
 * nt.ko (x86_64): hosts LiberNT amd64 ntoskrnl.exe + hal_fki.dll as PE32+ blobs
 * inside Linux via the multi-domain Foreign Kernel Interface (fki.ko).
 *
 * Disjoint 48-bit KVA layout (permanently above Linux KASLR vaddr_end=PML4[508]):
 *   PML4[495] PDPT[0] 0xfffff78000000000: KI_USER_SHARED_DATA (1 page via fki_window_l1)
 *   PML4[509] 0xfffffe8000000000..0xfffffeffffffffff (512 GiB, permanently unused by Linux):
 *     PDPT[0]:        Boot data, ntoskrnl.exe, hal_fki.dll, fki_disk.sys, fastfat.sys, SYSTEM, NLS
 *     PDPT[1..255]:   NVS System PTEs, NonPagedPool, PagedPool, Session Space (1 GiB, depth=1)
 *     PDPT[256..511]: NVS 4 KiB direct physical map of nt_ram (0xfffffec000000000 + pa, 256 GiB)
 */
#include <linux/module.h>
#include <linux/spinlock.h>
#include <linux/cpumask.h>
#include <linux/smp.h>
#include <asm/current.h>
#include <asm/desc.h>
#include <linux/string.h>
#include "../fki-ko/fki.h"
#include "nt_fki_abi.h"
#include "pe_loader.h"
#include "world_nt_x86.h"
#include "nt_net.h"
#include "nt_gpu.h"

#define NT_SHARED_BASE        0xfffff78000000000ULL	/* PML4[495] PDPT[0] KI_USER_SHARED_DATA */
#define NT_HIGH_BASE          0xfffffe8000000000ULL	/* PML4[509] PDPT[0] kernel/hal/boot */
#define NT_DIRECT_BASE        0xfffffec000000000ULL	/* PML4[509] PDPT[256..] direct physmap */
#define NT_FAULT_LO           0xfffffe8000000000ULL
#define NT_FAULT_HI           0xffffff0000000000ULL	/* PML4[509] */

#define NT_PML4_FIRST         509U
#define NT_PML4_LAST          509U

/* Physical/offset layout inside nt_ram */
#define NT_BOOT_DATA_OFF      0x00010000ULL	/* [64 KiB .. 2 MiB): LPB, NLS, strings */
#define NT_NTOS_OFF           0x00200000ULL	/* [2 MiB .. 18 MiB): ntoskrnl.exe */
#define NT_HAL_OFF            0x01200000ULL	/* [18 MiB .. 19 MiB): hal_fki.dll */
#define NT_DISKDRV_OFF        0x01300000ULL	/* [19 MiB .. 20 MiB): fki_disk.sys */
#define NT_FSDRV_OFF          0x01400000ULL	/* [20 MiB .. 21 MiB): fastfat.sys */
#define NT_HIVE_OFF           0x01500000ULL	/* [21 MiB .. 22 MiB): SYSTEM registry hive */
#define NT_PT_POOL_OFF        0x01600000ULL	/* [22 MiB .. 24 MiB): boot page tables + SharedUserData */
#define NT_FREE_RAM_OFF       0x02000000ULL	/* [24 MiB .. ram_mb): LoaderFree DRAM */

#define NT_BOOT_DATA_VA       (NT_HIGH_BASE + NT_BOOT_DATA_OFF)
#define NT_NTOS_LOAD_VA       (NT_HIGH_BASE + NT_NTOS_OFF)
#define NT_HAL_LOAD_VA        (NT_HIGH_BASE + NT_HAL_OFF)
#define NT_DISKDRV_LOAD_VA    (NT_HIGH_BASE + NT_DISKDRV_OFF)
#define NT_FSDRV_LOAD_VA      (NT_HIGH_BASE + NT_FSDRV_OFF)
#define NT_HIVE_LOAD_VA       (NT_HIGH_BASE + NT_HIVE_OFF)

#define X86_PTE_P             (1ULL << 0)
#define X86_PTE_RW            (1ULL << 1)
#define X86_PTE_A             (1ULL << 5)
#define X86_PTE_D             (1ULL << 6)
#define X86_PTE_PS            (1ULL << 7)
#define X86_PTE_NX            (1ULL << 63)

/* Byte-verified LiberNT amd64 LOADER_PARAMETER_BLOCK constants */
#define LPB_SIZE              0x148U
#define LPB_EXT_SIZE          0x1000U
#define KLDR_ENTRY_SIZE       0xa0U
#define BOOT_DRV_ENTRY_SIZE   0x40U
#define MEM_DESC_SIZE         0x28U

/* TYPE_OF_MEMORY values */
#define LOADER_FREE           2U
#define LOADER_OSLOADER_HEAP  7U
#define LOADER_SYSTEM_CODE    9U
#define LOADER_HAL_CODE       10U
#define LOADER_BOOT_DRIVER    11U
#define LOADER_MEMORY_DATA    12U
#define LOADER_REGISTRY_DATA  19U
#define LOADER_NLS_DATA       21U

static char *image = "nt/ntoskrnl.exe";
module_param(image, charp, 0444);
static char *hal = "nt/hal_fki.dll";
module_param(hal, charp, 0444);
static char *disk_drv = "";
module_param(disk_drv, charp, 0444);
static char *fs_drv = "";
module_param(fs_drv, charp, 0444);
static char *hive = "";
module_param(hive, charp, 0444);
static char *nls_ansi = "";
module_param(nls_ansi, charp, 0444);
static char *nls_oem = "";
module_param(nls_oem, charp, 0444);
static char *nls_uni = "";
module_param(nls_uni, charp, 0444);
static char *disk = "";
module_param(disk, charp, 0444);
static char *load_options = "/DEBUG /DEBUGGER=WINDBG /DEBUGPORT=COM1 /SYNCLOG";
module_param(load_options, charp, 0444);
static int ram_mb = 128;
module_param(ram_mb, int, 0444);
static int stop_at_hal_init0 = 1;
module_param(stop_at_hal_init0, int, 0444);
static int stop_at_phase1 = 0;
module_param(stop_at_phase1, int, 0444);
static int hold_ms = 0;
module_param(hold_ms, int, 0444);
static int async = 0;
module_param(async, int, 0444);
static int cpu = 1;
module_param(cpu, int, 0444);
static int ncpus = 0;
module_param(ncpus, int, 0444);
static int fb_width = 0;
module_param(fb_width, int, 0444);
static int fb_height = 0;
module_param(fb_height, int, 0444);
static char *fb_dump = "";
module_param(fb_dump, charp, 0444);
static char *input_in = "";
module_param(input_in, charp, 0444);

_Static_assert(offsetof(struct pcpu_hot, cpu_number) == 12, "pcpu_hot.cpu_number offset");
struct nt_cpu_state nt_cpu_states[NT_MAX_CPUS];
struct nt_cpu_state *nt_linux_to_cpu[256];
static int nt_ncpus = 1;
static DEFINE_RAW_SPINLOCK(nt_log_lock);
static DEFINE_RAW_SPINLOCK(nt_pml4_lock);
static struct fki_domain *nt_dom;
static atomic_t nt_aborted = ATOMIC_INIT(0);
static void *nt_run_thread;

static inline struct nt_cpu_state *nt_cur_cpu(void)
{
	int c = raw_smp_processor_id();
	if (c >= 0 && c < 256 && nt_linux_to_cpu[c])
		return nt_linux_to_cpu[c];
	return &nt_cpu_states[0];
}
static int nt_resources_live;
static int nt_chan0_open;
static int nt_chan1_open;

static struct fki_region nt_ram;
static struct fki_region nt_fb_mem;
static int nt_fb_is_ivshmem;
static void *nt_fb_file;
static void *nt_fb_thread;
static u64 nt_fb_bytes;
static void *nt_winsurf_va;
static unsigned long nt_winsurf_bytes;
static void *nt_input_file;
static fki_u64 nt_input_pos;
static u64 nt_pml4_off;		/* offset inside nt_ram of NT's private PML4 */
static u64 nt_shared_page_off;	/* offset inside nt_ram of KI_USER_SHARED_DATA page */
static u64 nt_pt_cur_off;	/* bump cursor inside [NT_PT_POOL_OFF .. NT_FREE_RAM_OFF) */
static unsigned long long *nt_shared_l1;
static int nt_shared_installed;
static int nt_pml4_installed;

static void *ntos_blob, *hal_blob, *hive_blob, *disk_drv_blob, *fs_drv_blob;
static void *nls_ansi_blob, *nls_oem_blob, *nls_uni_blob;
static const void *hive_data;
static unsigned long hive_sz;
static const void *nls_ansi_data, *nls_oem_data, *nls_uni_data;
static unsigned long nls_ansi_sz, nls_oem_sz, nls_uni_sz;
static void *nt_disk_handle;
static fki_u64 nt_disk_size;

static struct pe_image ntos_img, hal_img, disk_drv_img, fs_drv_img;
static int has_disk_drv, has_fs_drv;
unsigned long nt_r3_syscalls;
static u64 nt_loader_block_va;
static u64 nt_hal_bind_va;
static u64 nt_pf_cb_va;
unsigned long nt_pf_resolved_cnt;
/* Per-CPU pf_mbox / pf_last_* live in struct nt_cpu_state */
static struct nt_fki_bind_args nt_bind_args;
static unsigned long nt_milestones;
static unsigned long nt_kdprint_lines;

static char nt_line_buf[512];
static unsigned int nt_line_len;

static void nt_logs(const char *s)
{
	fki_log(s, strlen(s));
}

static void nt_logkv(const char *k, u64 v)
{
	char buf[128];
	char *p = buf;
	int i;

	while (*k && p < buf + sizeof(buf) - 22)
		*p++ = *k++;
	*p++ = ' '; *p++ = '0'; *p++ = 'x';
	for (i = 60; i >= 0; i -= 4)
		*p++ = "0123456789abcdef"[(v >> i) & 15];
	*p = '\0';
	nt_logs(buf);
}

static void nt_emit_line(const char *s, unsigned int len)
{
	char out[544];
	unsigned int n = len > 500 ? 500 : len;

	memcpy(out, "nt: ", 4);
	memcpy(out + 4, s, n);
	fki_log(out, n + 4);
	nt_kdprint_lines++;
}

static void nt_log_bytes(const char *s, unsigned long len)
{
	unsigned long i, flags;
	char line[512];
	unsigned int llen;

	if (!s || !len)
		return;
	fki_dom_chan_write(nt_dom, 0, s, len);
	raw_spin_lock_irqsave(&nt_log_lock, flags);
	for (i = 0; i < len; i++) {
		char c = s[i];

		if (c == '\r')
			continue;
		if (c == '\n') {
			if (nt_line_len > 0) {
				llen = nt_line_len > sizeof(line) ? sizeof(line) : nt_line_len;
				memcpy(line, nt_line_buf, llen);
				nt_line_len = 0;
				raw_spin_unlock_irqrestore(&nt_log_lock, flags);
				nt_emit_line(line, llen);
				raw_spin_lock_irqsave(&nt_log_lock, flags);
			}
			continue;
		}
		if (nt_line_len < sizeof(nt_line_buf) - 1)
			nt_line_buf[nt_line_len++] = c;
		if (nt_line_len >= sizeof(nt_line_buf) - 1) {
			llen = nt_line_len > sizeof(line) ? sizeof(line) : nt_line_len;
			memcpy(line, nt_line_buf, llen);
			nt_line_len = 0;
			raw_spin_unlock_irqrestore(&nt_log_lock, flags);
			nt_emit_line(line, llen);
			raw_spin_lock_irqsave(&nt_log_lock, flags);
		}
	}
	raw_spin_unlock_irqrestore(&nt_log_lock, flags);
}

static void nt_log_flush(void)
{
	unsigned long flags;
	char line[512];
	unsigned int llen = 0;

	raw_spin_lock_irqsave(&nt_log_lock, flags);
	if (nt_line_len > 0) {
		llen = nt_line_len > sizeof(line) ? sizeof(line) : nt_line_len;
		memcpy(line, nt_line_buf, llen);
		nt_line_len = 0;
	}
	raw_spin_unlock_irqrestore(&nt_log_lock, flags);
	if (llen > 0)
		nt_emit_line(line, llen);
}

/* ---- Page table builder inside nt_ram[NT_PT_POOL_OFF .. NT_FREE_RAM_OFF) ---- */

static u64 *nt_pt_va(u64 off)
{
	return (u64 *)((u8 *)nt_ram.va + off);
}

static u64 nt_pt_alloc_page(u64 *pa_out)
{
	u64 off;

	if (nt_pt_cur_off + 4096ULL > NT_FREE_RAM_OFF)
		return 0;
	off = nt_pt_cur_off;
	nt_pt_cur_off += 4096ULL;
	memset(nt_pt_va(off), 0, 4096);
	if (pa_out)
		*pa_out = nt_ram.pa + off;
	return off;
}

static int nt_pt_map_4k(u64 *pml4, u64 va, u64 pa, u64 flags)
{
	unsigned int i4 = (va >> 39) & 511U;
	unsigned int i3 = (va >> 30) & 511U;
	unsigned int i2 = (va >> 21) & 511U;
	unsigned int i1 = (va >> 12) & 511U;
	u64 *pdpt, *pd, *pt;
	u64 tpa, toff;

	if (!(pml4[i4] & X86_PTE_P)) {
		toff = nt_pt_alloc_page(&tpa);
		if (!toff)
			return -ENOMEM;
		pml4[i4] = (tpa & ~0xfffULL) | X86_PTE_P | X86_PTE_RW | X86_PTE_A;
	}
	pdpt = nt_pt_va((pml4[i4] & 0x000ffffffffff000ULL) - nt_ram.pa);

	if (!(pdpt[i3] & X86_PTE_P)) {
		toff = nt_pt_alloc_page(&tpa);
		if (!toff)
			return -ENOMEM;
		pdpt[i3] = (tpa & ~0xfffULL) | X86_PTE_P | X86_PTE_RW | X86_PTE_A;
	}
	pd = nt_pt_va((pdpt[i3] & 0x000ffffffffff000ULL) - nt_ram.pa);

	if (!(pd[i2] & X86_PTE_P)) {
		toff = nt_pt_alloc_page(&tpa);
		if (!toff)
			return -ENOMEM;
		pd[i2] = (tpa & ~0xfffULL) | X86_PTE_P | X86_PTE_RW | X86_PTE_A;
	}
	pt = nt_pt_va((pd[i2] & 0x000ffffffffff000ULL) - nt_ram.pa);

	pt[i1] = (pa & ~0xfffULL) | flags;
	return 0;
}

static void nt_sync_kernel_pml4_to_linux(void)
{
	u64 *pml4 = nt_pt_va(nt_pml4_off);
	unsigned int slot;
	unsigned long flags;

	raw_spin_lock_irqsave(&nt_pml4_lock, flags);
	for (slot = NT_PML4_FIRST; slot <= NT_PML4_LAST; slot++) {
		u64 desc = READ_ONCE(pml4[slot]);
		if (desc & X86_PTE_P)
			fki_pml4_set(slot, desc);
	}
	raw_spin_unlock_irqrestore(&nt_pml4_lock, flags);
}

static int nt_window_setup(unsigned long bytes)
{
	unsigned long n2m = (bytes + (2UL << 20) - 1) >> 21;
	u64 *pml4, *spd, *spt;
	u64 pml4_pa, shared_pa, spd_pa, spt_pa, spd_off, spt_off, off;
	fki_u64 sl1_pa = 0;
	int err;

	if (n2m < 32)
		n2m = 32;	/* minimum 64 MiB */
	if (n2m > 2048)
		n2m = 2048;

	/* Claim PDPT[0] of PML4[495] via fki_window_l1 (coexists safely with Linux KASLR vmemmap) */
	err = fki_window_l1(NT_SHARED_BASE, &nt_shared_l1, &sl1_pa);
	if (err) {
		nt_logs("nt: fki_window_l1(PML4[495]) failed");
		return err;
	}
	if (nt_shared_l1[0] & X86_PTE_P) {
		nt_logs("nt: PML4[495] PDPT[0] already occupied");
		return -EBUSY;
	}

	err = fki_contig_alloc(n2m << 21, &nt_ram);
	if (err) {
		nt_logkv("nt: fki_contig_alloc failed", (u64)(long)err);
		return err;
	}
	memset(nt_ram.va, 0, nt_ram.size);

	nt_pt_cur_off = NT_PT_POOL_OFF;
	nt_pml4_off = nt_pt_alloc_page(&pml4_pa);
	nt_shared_page_off = nt_pt_alloc_page(&shared_pa);
	spd_off = nt_pt_alloc_page(&spd_pa);
	spt_off = nt_pt_alloc_page(&spt_pa);
	if (!nt_pml4_off || !nt_shared_page_off || !spd_off || !spt_off) {
		err = -ENOMEM;
		goto err_ram;
	}

	/* 1. PML4[495] PDPT[0]: KI_USER_SHARED_DATA (1 page RW, NX, tables inside nt_ram) */
	spt = nt_pt_va(spt_off);
	spt[0] = (shared_pa & ~0xfffULL) | X86_PTE_P | X86_PTE_RW | X86_PTE_A | X86_PTE_D | X86_PTE_NX;
	spd = nt_pt_va(spd_off);
	spd[0] = (spt_pa & ~0xfffULL) | X86_PTE_P | X86_PTE_RW | X86_PTE_A;
	fki_window_set(&nt_shared_l1[0], (spd_pa & ~0xfffULL) | X86_PTE_P | X86_PTE_RW | X86_PTE_A);
	nt_shared_installed = 1;

	pml4 = nt_pt_va(nt_pml4_off);
	/* Copy Linux + XNU upper half (including PML4[495] with our PDPT[0]), then clear NT's PML4[509] */
	fki_pml4_copy_upper(pml4);
	{
		unsigned int s;
		for (s = NT_PML4_FIRST; s <= NT_PML4_LAST; s++)
			pml4[s] = 0;
	}

	/* 2. PML4[509] PDPT[0]: boot data, ntoskrnl.exe, hal_fki.dll, drivers, SYSTEM hive ([0 .. NT_PT_POOL_OFF)) */
	for (off = 0; off < NT_PT_POOL_OFF; off += 4096ULL) {
		err = nt_pt_map_4k(pml4, NT_HIGH_BASE + off, nt_ram.pa + off,
				   X86_PTE_P | X86_PTE_RW | X86_PTE_A | X86_PTE_D);
		if (err)
			goto err_shared;
	}

	/* 3. PML4[509] PDPT[256..]: 4 KiB direct physical map of entire nt_ram + PML4[495]'s PDPT page */
	for (off = 0; off < nt_ram.size; off += 4096ULL) {
		u64 pa = nt_ram.pa + off;
		err = nt_pt_map_4k(pml4, NT_DIRECT_BASE + pa, pa,
				   X86_PTE_P | X86_PTE_RW | X86_PTE_A | X86_PTE_D | X86_PTE_NX);
		if (err)
			goto err_shared;
	}
	err = nt_pt_map_4k(pml4, NT_DIRECT_BASE + sl1_pa, sl1_pa,
			   X86_PTE_P | X86_PTE_RW | X86_PTE_A | X86_PTE_D | X86_PTE_NX);
	if (err)
		goto err_shared;

	/* Install PML4[509] into Linux init_top_pgt (above KASLR vaddr_end=PML4[508], always free!) */
	err = fki_pml4_set(509, pml4[509]);
	if (err) {
		nt_logkv("nt: fki_pml4_set(509) failed", (u64)(long)err);
		goto err_pml4;
	}
	nt_pml4_installed = 1;

	nt_logkv("nt: mapped PML4[509] window at", NT_HIGH_BASE);
	nt_logkv("nt: mapped PML4[495] SharedUserData at", NT_SHARED_BASE);
	nt_logkv("nt: mapped PML4[509] direct physmap at", NT_DIRECT_BASE + nt_ram.pa);
	nt_logkv("nt: backing RAM physBase", nt_ram.pa);
	nt_logkv("nt: backing RAM size", nt_ram.size);
	nt_logkv("nt: private PML4 phys", pml4_pa);
	nt_logkv("nt: boot PT pages used", (nt_pt_cur_off - NT_PT_POOL_OFF) >> 12);
	return 0;

err_pml4:
	{
		unsigned int s;
		for (s = NT_PML4_FIRST; s <= NT_PML4_LAST; s++)
			fki_pml4_set(s, 0);
	}
err_shared:
	if (nt_shared_installed && nt_shared_l1) {
		fki_window_set(&nt_shared_l1[0], 0);
		nt_shared_installed = 0;
	}
err_ram:
	fki_contig_free(&nt_ram);
	nt_ram.va = NULL;
	return err;
}

static void nt_window_teardown(void)
{
	if (nt_shared_installed && nt_shared_l1) {
		fki_window_set(&nt_shared_l1[0], 0);
		nt_shared_installed = 0;
	}
	if (nt_pml4_installed) {
		unsigned int s;
		for (s = NT_PML4_FIRST; s <= NT_PML4_LAST; s++)
			fki_pml4_set(s, 0);
		nt_pml4_installed = 0;
	}
	if (nt_ram.va) {
		fki_contig_free(&nt_ram);
		nt_ram.va = NULL;
	}
}

void nt_pf_trampoline_failed(unsigned long far, unsigned long esr,
			     unsigned long rip, unsigned int status)
{
	struct nt_cpu_state *st = nt_cur_cpu();
	unsigned long rsp = (unsigned long)st->pf_mbox[1];
	nt_log_flush();
	nt_logkv("nt: MmAccessFault returned error", (u64)status);
	nt_logkv("nt: FAULT far", far);
	nt_logkv("nt: FAULT err", esr);
	nt_logkv("nt: FAULT rip", rip);
	nt_logkv("nt: FAULT rva", rip >= ntos_img.load_base ? rip - ntos_img.load_base : 0);
	nt_logkv("nt: FAULT rsp", rsp);
	if (rsp >= 0xfffffe8000000000ULL && rsp < 0xfffffec000000000ULL && (rsp & 7) == 0) {
		unsigned long *sp = (unsigned long *)rsp;
		int i, printed = 0;
		nt_logkv("nt: FAULT kwfso_obj", sp[0x80 / 8]);
		nt_logkv("nt: FAULT kwfso_ret", sp[0x508 / 8]);
		for (i = 160; i < 320 && printed < 16; i++) {
			unsigned long v = sp[i];
			if (v >= 0xfffffe8040000000ULL && v < 0xfffffec000000000ULL) {
				nt_logkv("nt: FAULT bt_sys", v);
				printed++;
			}
		}
	}
}

static int nt_fault_handler(unsigned long far, unsigned long esr, void *regs)
{
	unsigned long rip = fki_regs_pc(regs);
	unsigned long rsp = fki_regs_lr(regs);

	/*
	 * NT Ring 0 DebugService / DebugService2 emits `int 0x2d; int3` (cd 2d cc)
	 * for DbgLoadImageSymbols / DbgUnloadImageSymbols / DbgPrint. Under FKI,
	 * Linux treats int 0x2d as an unused IRQ and returns directly to the
	 * trailing int3 (0xcc), which traps here with esr=(1UL<<63) and rip just
	 * past 0xcc. Acknowledge cleanly with STATUS_SUCCESS (RAX=0).
	 */
	if (esr == (1UL << 63) && rip >= NT_FAULT_LO + 3 && rip < NT_FAULT_HI) {
		const unsigned char *p = (const unsigned char *)(rip - 3);
		if (p[0] == 0xcd && p[1] == 0x2d && p[2] == 0xcc) {
			fki_regs_set_reg(regs, FKI_X86_RAX, 0);
			return 0;
		}
	}

	/*
	 * Trampoline recoverable NT page faults OUT of kprobe context (fki_pf_pre)
	 * onto the faulting NT kernel stack before invoking MmAccessFault.
	 * This lets MmAccessFault take nested page faults (e.g. IoPageRead ->
	 * fastfat.sys touching PagedPool/Cc) and call fki_file_rw cleanly with
	 * current_kprobe == NULL and normal fki_enter preempt_count.
	 */
	if (nt_pf_cb_va && !(esr & (1UL << 63)) &&
	    ((far >= NT_FAULT_LO && far < NT_FAULT_HI) || far < 0x0000800000000000ULL) &&
	    rsp >= 0xffff800000000000ULL && (rsp & 7) == 0 &&
	    !(far >= rsp - 4096UL && far < rsp + 64UL)) {
		struct nt_cpu_state *st = nt_cur_cpu();
		if (far == st->pf_last_far && rip == st->pf_last_rip && esr == st->pf_last_esr) {
			st->pf_repeat++;
		} else {
			st->pf_last_far = far;
			st->pf_last_rip = rip;
			st->pf_last_esr = esr;
			st->pf_repeat = 0;
		}
		if (st->pf_repeat <= 16) {
			st->pf_mbox[0] = rip;
			st->pf_mbox[1] = rsp;
			st->pf_mbox[2] = esr;
			st->pf_mbox[3] = far;
			st->pf_mbox[4] = (esr & 4UL) ? 1UL : 0UL;
			st->pf_mbox[5] = nt_pf_cb_va;
			fki_regs_set_pc(regs, (unsigned long)nt_pf_trampoline);
			return 0;
		}
		nt_log_flush();
		nt_logkv("nt: repeated #PF loop aborted, count", st->pf_repeat);
	}

	nt_log_flush();
	nt_logkv("nt: FAULT far", far);
	nt_logkv("nt: FAULT err", esr);
	nt_logkv("nt: FAULT rip", rip);
	nt_logkv("nt: FAULT rva", rip >= ntos_img.load_base ? rip - ntos_img.load_base : 0);
	nt_logkv("nt: FAULT rsp", rsp);
	nt_logkv("nt: FAULT rcx", fki_regs_reg(regs, FKI_X86_RCX));
	nt_logkv("nt: FAULT rdx", fki_regs_reg(regs, FKI_X86_RDX));
	nt_logkv("nt: FAULT r8",  fki_regs_reg(regs, FKI_X86_R8));
	if (rsp >= 0xffff800000000000ULL && (rsp & 7) == 0) {
		unsigned long *sp = (unsigned long *)rsp;
		unsigned long page_end = rsp + 0x1000UL;
		int i, printed = 0;
		nt_logkv("nt: FAULT rsp", rsp);
		for (i = 0; i < 256 && printed < 16 && (unsigned long)&sp[i + 1] <= page_end; i++) {
			if (sp[i] >= ntos_img.load_base && sp[i] < ntos_img.load_base + ntos_img.image_size) {
				nt_logkv("nt: FAULT bt_rva", sp[i] - ntos_img.load_base);
				printed++;
			} else if (sp[i] >= 0xfffffe8000000000ULL && sp[i] < 0xfffffec000000000ULL && (sp[i] & 0xfff) != 0) {
				nt_logkv("nt: FAULT bt_va", sp[i]);
				printed++;
			}
		}
	}
	atomic_set(&nt_aborted, 1);
	{
		int ci;
		for (ci = 0; ci < nt_ncpus; ci++) {
			WRITE_ONCE(nt_cpu_states[ci].ipi_wake, 1U);
			WRITE_ONCE(nt_cpu_states[ci].ap_start_flag, 1UL);
			smp_mb();
			if (nt_cpu_states[ci].kthread)
				fki_thread_wake(nt_cpu_states[ci].kthread);
			fki_dom_kick_cpu(nt_dom, nt_cpu_states[ci].linux_cpu);
		}
	}
	fki_regs_set_pc(regs, (unsigned long)nt_world_fault_abort);
	return 0;
}

static void nt_abort_all(void)
{
	int i;
	atomic_set(&nt_aborted, 1);
	for (i = 0; i < nt_ncpus; i++) {
		WRITE_ONCE(nt_cpu_states[i].ipi_wake, 1U);
		WRITE_ONCE(nt_cpu_states[i].ap_start_flag, 1UL);
		smp_mb();
		if (nt_cpu_states[i].kthread)
			fki_thread_wake(nt_cpu_states[i].kthread);
		fki_dom_kick_cpu(nt_dom, nt_cpu_states[i].linux_cpu);
	}
}

static u64 nt_last_yield_tsc[NT_MAX_CPUS];

static void nt_maybe_yield(void)
{
	struct nt_cpu_state *st = nt_cur_cpu();
	int idx = st ? (st->nt_cpu_idx & (NT_MAX_CPUS - 1)) : 0;
	fki_u64 now = fki_counter();
	fki_u64 thresh = fki_counter_frequency() / 2000ULL; /* ~0.5 ms */

	if (thresh < 200000ULL)
		thresh = 200000ULL;
	if (now - nt_last_yield_tsc[idx] >= thresh) {
		nt_last_yield_tsc[idx] = now;
		fki_yield();
	}
}

long nt_hook(unsigned long call, unsigned long a1, unsigned long a2, unsigned long *ret_out)
{
	if (ret_out)
		*ret_out = 0;

	if (call != NT_FKI_CALL_LOG && atomic_read(&nt_aborted))
		return 1;

	if (!atomic_read(&nt_aborted) &&
	    call != NT_FKI_CALL_IDLE && call != NT_FKI_CALL_YIELD &&
	    call != NT_FKI_CALL_HALT && call != NT_FKI_CALL_COUNTER &&
	    call != NT_FKI_CALL_FREQ) {
		nt_maybe_yield();
		if (async && (fki_thread_should_stop() || atomic_read(&nt_aborted)))
			return 1;
	}

	switch (call) {
	case NT_FKI_CALL_LOG:
		if (a1 && a2)
			nt_log_bytes((const char *)a1, a2);
		return 0;

	case NT_FKI_CALL_COUNTER:
		if (ret_out)
			*ret_out = (unsigned long)fki_counter();
		return 0;

	case NT_FKI_CALL_FREQ:
		if (ret_out)
			*ret_out = (unsigned long)fki_counter_frequency();
		return 0;

	case NT_FKI_CALL_WALLCLOCK:
		if (a1 && a2)
			fki_realtime((fki_u64 *)a1, (fki_u64 *)a2);
		return 0;

	case NT_FKI_CALL_IDLE: {
		struct nt_cpu_state *st = nt_cur_cpu();
		fki_u64 ns = a1 ? (fki_u64)a1 : 5000000ULL;
		fki_u64 freq = fki_counter_frequency();
		fki_u64 ticks = (ns > 1000000000ULL) ? freq : (ns * (freq / 1000000ULL)) / 1000ULL;

		if (async && fki_thread_should_stop())
			return 1;
		fki_dom_idle_until(nt_dom, fki_counter() + ticks, ns, &st->ipi_wake);
		xchg(&st->ipi_wake, 0);
		if (async && fki_thread_should_stop())
			return 1;
		return 0;
	}

	case NT_FKI_CALL_YIELD:
		if (async && fki_thread_should_stop())
			return 1;
		fki_yield();
		return 0;

	case NT_FKI_CALL_SYNC_PML4:
		nt_sync_kernel_pml4_to_linux();
		return 0;

	case NT_FKI_CALL_FLUSH_TLB:
		fki_tlb_flush_all();
		return 0;

	case NT_FKI_CALL_DISK_SIZE:
		if (ret_out)
			*ret_out = (unsigned long)nt_disk_size;
		return 0;

	case NT_FKI_CALL_DISK_RW: {
		struct nt_fki_disk_req *req = (struct nt_fki_disk_req *)a1;
		long rc;

		if (!req || !nt_disk_handle) {
			if (req)
				req->status = 1;
			return 0;
		}
		rc = fki_file_rw(nt_disk_handle, req->is_write != 0,
				 (void *)(unsigned long)req->buf,
				 (unsigned long)req->len, req->offset);
		req->status = (rc < 0) ? 1U : 0U;
		if (ret_out)
			*ret_out = (rc > 0) ? (unsigned long)rc : 0;
		return 0;
	}

	case NT_FKI_CALL_CHAN_READ: {
		long n = 0;
		if (a1 && a2)
			n = fki_dom_chan_read(nt_dom, 0, (void *)a1, a2);
		if (ret_out)
			*ret_out = n > 0 ? (unsigned long)n : 0;
		return 0;
	}

	case NT_FKI_CALL_CHAN_WRITE:
		if (a1 && a2)
			fki_dom_chan_write(nt_dom, 0, (const void *)a1, a2);
		return 0;

	case NT_FKI_CALL_SET_PF_CB:
		nt_pf_cb_va = a1;
		return 0;

	case NT_FKI_CALL_RING3_RUN: {
		struct nt_cpu_state *st = nt_cur_cpu();
		struct nt_ring3_ctx *ctx = (struct nt_ring3_ctx *)a1;
		u64 kind;

		if (!ctx)
			return 0;
		if (async && fki_thread_should_stop())
			return 1;
		st->r3_tss_sp0_ptr = (unsigned long long)(unsigned long)fki_tss_sp0_ptr();
		kind = nt_ring3_enter_asm(ctx);
		if (kind == NT_R3_EXIT_SYSCALL)
			nt_r3_syscalls++;
		if (ret_out)
			*ret_out = (unsigned long)kind;
		if (async && fki_thread_should_stop())
			return 1;
		return 0;
	}

	case NT_FKI_CALL_INPUT_READ: {
		long n = 0;
		if (a1 && a2) {
			n = fki_dom_input_read(nt_dom, (void *)a1, a2);
			if (n == 0 && nt_input_file) {
				n = fki_file_rw(nt_input_file, 0, (void *)a1, a2, nt_input_pos);
				if (n > 0)
					nt_input_pos += (fki_u64)n;
				else
					n = 0;
			}
		}
		if (ret_out)
			*ret_out = (unsigned long)n;
		return 0;
	}

	case NT_FKI_CALL_CHAN1_READ: {
		long n = 0;
		if (a1 && a2)
			n = fki_dom_chan_read(nt_dom, 1, (void *)a1, a2);
		if (ret_out)
			*ret_out = n > 0 ? (unsigned long)n : 0;
		return 0;
	}

	case NT_FKI_CALL_CHAN1_WRITE:
		if (a1 && a2)
			fki_dom_chan_write(nt_dom, 1, (const void *)a1, a2);
		return 0;

	case NT_FKI_CALL_HOSTCALL: {
		struct nt_fki_hostcall_req *hr = (struct nt_fki_hostcall_req *)a1;
		long rc = -EINVAL;
		if (hr && hr->req_buf && hr->resp_buf && hr->req_len > 0 && hr->resp_max > 0) {
			rc = fki_dom_hostcall(nt_dom,
					      (const void *)(unsigned long)hr->req_buf,
					      (unsigned long)hr->req_len,
					      (void *)(unsigned long)hr->resp_buf,
					      (unsigned long)hr->resp_max);
		}
		if (hr)
			hr->result = rc;
		if (ret_out)
			*ret_out = (rc > 0) ? (unsigned long)rc : 0;
		return 0;
	}

	case NT_FKI_CALL_FB_INFO: {
		struct nt_fki_fb_info *fi = (struct nt_fki_fb_info *)a1;
		if (fi) {
			fi->pa = nt_fb_mem.va ? nt_fb_mem.pa : 0;
			fi->size = nt_fb_bytes;
			fi->width = (u32)fb_width;
			fi->height = (u32)fb_height;
			fi->stride = (u32)fb_width * 4U;
			fi->bpp = 32U;
		}
		return 0;
	}

	case NT_FKI_CALL_WINSURF_INFO:
		if (ret_out)
			*ret_out = nt_winsurf_bytes;
		return 0;

	case NT_FKI_CALL_WINSURF_WRITE: {
		struct nt_fki_winsurf_req *wr = (struct nt_fki_winsurf_req *)a1;
		unsigned long written = 0;

		if (wr && nt_winsurf_va && wr->buf && wr->len > 0 &&
		    wr->offset < (u64)nt_winsurf_bytes &&
		    (u64)wr->len <= (u64)nt_winsurf_bytes - wr->offset) {
			memcpy((u8 *)nt_winsurf_va + wr->offset,
			       (const void *)(unsigned long)wr->buf,
			       (size_t)wr->len);
			written = (unsigned long)wr->len;
		}
		if (ret_out)
			*ret_out = written;
		return 0;
	}

	case NT_FKI_CALL_NET_INFO:
		if (a1)
			nt_net_get_info((struct nt_fki_net_info *)a1);
		return 0;

	case NT_FKI_CALL_NET_TX:
		if (a1 && a2) {
			int rc = nt_net_tx_from_nt((const void *)a1, (size_t)a2);
			if (ret_out)
				*ret_out = (rc == 0) ? a2 : 0;
		}
		return 0;

	case NT_FKI_CALL_NET_RX:
		if (a1 && a2) {
			size_t n = nt_net_rx_to_nt((void *)a1, (size_t)a2);
			if (ret_out)
				*ret_out = (unsigned long)n;
		}
		return 0;

	case NT_FKI_CALL_GPU_RPC:
		if (a1) {
			int rc = nt_gpu_rpc((struct nt_fki_gpu_rpc_req *)a1);
			if (ret_out)
				*ret_out = (unsigned long)(long)rc;
		}
		return 0;

	case NT_FKI_CALL_GPU_MAP:
		if (a1) {
			int rc = nt_gpu_map((struct nt_fki_gpu_map_req *)a1);
			if (ret_out)
				*ret_out = (unsigned long)(long)rc;
		}
		return 0;

	case NT_FKI_CALL_CPU_COUNT:
		if (ret_out)
			*ret_out = (unsigned long)nt_ncpus;
		return 0;

	case NT_FKI_CALL_START_AP: {
		const struct nt_fki_start_ap_req *req = (const struct nt_fki_start_ap_req *)a1;
		if (req && req->proc_num > 0 && req->proc_num < (u32)nt_ncpus &&
		    nt_cpu_states[req->proc_num].kthread) {
			struct nt_cpu_state *ap = &nt_cpu_states[req->proc_num];
			ap->ap_req = *req;
			smp_wmb();
			WRITE_ONCE(ap->ap_start_flag, 1UL);
			fki_thread_wake(ap->kthread);
			if (ret_out)
				*ret_out = 1;
		}
		return 0;
	}

	case NT_FKI_CALL_SEND_IPI: {
		unsigned long mask = a1;
		int i;
		for (i = 0; i < nt_ncpus; i++) {
			if (!(mask & (1UL << i)))
				continue;
			WRITE_ONCE(nt_cpu_states[i].ipi_wake, 1U);
			smp_mb();
			fki_dom_kick_cpu(nt_dom, nt_cpu_states[i].linux_cpu);
		}
		return 0;
	}

	case NT_FKI_CALL_MILESTONE:
		nt_milestones |= (1UL << a1);
		nt_log_flush();
		nt_logkv("nt: milestone reached", a1);
		if (a1 == NT_FKI_MILESTONE_HAL_INIT_PHASE0 && hold_ms > 0) {
			fki_u64 freq = fki_counter_frequency();
			fki_u64 deadline = fki_counter() + (freq / 1000ULL) * (fki_u64)hold_ms;
			unsigned int beat = 0;

			while (fki_counter() < deadline) {
				if (async && fki_thread_should_stop())
					break;
				fki_dom_idle_until(nt_dom, fki_counter() + (freq / 5ULL), 200000000ULL, NULL);
				beat++;
				if (beat % 5 == 0) {
					const char msg[] = "[nt] co-resident heartbeat alive in PML4[509]\n";
					nt_log_bytes(msg, sizeof(msg) - 1);
				}
			}
			nt_log_flush();
		}
		return 0;

	case NT_FKI_CALL_HALT:
		nt_log_flush();
		nt_logkv("nt: HALT (clean stop), reason", a1);
		nt_abort_all();
		return 1;

	default:
		nt_logkv("nt: unknown upcall", call);
		return 0;
	}
}

/* Helpers to write little-endian fields and UTF-16LE UNICODE_STRING into NT boot memory */
struct nt_bump {
	u64 base;
	u64 cur;
	u64 end;
};

static u64 bump_alloc(struct nt_bump *b, u64 size, u64 align)
{
	u64 p = (b->cur + align - 1) & ~(align - 1);

	if (p + size > b->end)
		return 0;
	memset((void *)p, 0, size);
	b->cur = p + size;
	return p;
}

static u64 bump_cstr(struct nt_bump *b, const char *s)
{
	u64 len = strlen(s) + 1;
	u64 p = bump_alloc(b, len, 8);

	if (p)
		memcpy((void *)p, s, len);
	return p;
}

static void write_unicode_string(struct nt_bump *b, u64 ustr_va, const char *ascii)
{
	u16 chars = (u16)strlen(ascii);
	u16 bytes = chars * 2;
	u64 buf = bump_alloc(b, (u64)(chars + 1) * 2, 2);
	u16 i;

	if (!buf)
		return;
	for (i = 0; i <= chars; i++)
		((u16 *)buf)[i] = (u16)(unsigned char)ascii[i];
	*(u16 *)(ustr_va + 0) = bytes;
	*(u16 *)(ustr_va + 2) = bytes + 2;
	*(u64 *)(ustr_va + 8) = buf;
}

static void init_list_head(u64 head_va)
{
	*(u64 *)(head_va + 0) = head_va;
	*(u64 *)(head_va + 8) = head_va;
}

static void list_append(u64 head_va, u64 entry_va)
{
	u64 prev = *(u64 *)(head_va + 8);

	*(u64 *)(entry_va + 0) = head_va;
	*(u64 *)(entry_va + 8) = prev;
	*(u64 *)(prev + 0) = entry_va;
	*(u64 *)(head_va + 8) = entry_va;
}

static int add_mem_desc(struct nt_bump *b, u64 lpb, u32 type, u64 off_start, u64 off_end)
{
	u64 desc;

	if (off_end <= off_start)
		return 0;
	desc = bump_alloc(b, MEM_DESC_SIZE, 16);
	if (!desc)
		return -ENOMEM;
	*(u32 *)(desc + 0x10) = type;
	*(u64 *)(desc + 0x18) = (nt_ram.pa + off_start) >> 12;
	*(u64 *)(desc + 0x20) = (off_end - off_start) >> 12;
	list_append(lpb + 0x20, desc);
	return 0;
}

static int nt_build_loader_block(void)
{
	struct nt_bump b = {
		.base = NT_BOOT_DATA_VA,
		.cur  = NT_BOOT_DATA_VA,
		.end  = NT_NTOS_LOAD_VA,
	};
	u64 lpb, ext, ldr_ntos, ldr_hal, nls_blk, nls_pages, nls_total_sz;
	u64 nls_start_off, nls_end_off, hal_disp, arc_info;
	u64 a_sz, o_sz, u_sz;
	int err;

	lpb = bump_alloc(&b, LPB_SIZE, 64);
	ext = bump_alloc(&b, LPB_EXT_SIZE, 64);
	ldr_ntos = bump_alloc(&b, KLDR_ENTRY_SIZE, 16);
	ldr_hal = bump_alloc(&b, KLDR_ENTRY_SIZE, 16);
	nls_blk = bump_alloc(&b, 32, 16);
	arc_info = bump_alloc(&b, 16, 16);
	if (!lpb || !ext || !ldr_ntos || !ldr_hal || !nls_blk || !arc_info)
		return -ENOMEM;

	init_list_head(arc_info);

	/* Header */
	*(u32 *)(lpb + 0x00) = 10;		/* OsMajorVersion = Windows 10/11 */
	*(u32 *)(lpb + 0x04) = 0;		/* OsMinorVersion */
	*(u32 *)(lpb + 0x08) = LPB_SIZE;	/* Size */

	/* Initialize all LIST_ENTRY heads in [0x10 .. 0x7f] */
	init_list_head(lpb + 0x10);		/* LoadOrderListHead */
	init_list_head(lpb + 0x20);		/* MemoryDescriptorListHead */
	init_list_head(lpb + 0x30);		/* BootDriverListHead */
	init_list_head(lpb + 0x40);		/* EarlyLaunchListHead */
	init_list_head(lpb + 0x50);		/* CoreDriverListHead */
	init_list_head(lpb + 0x60);		/* CoreExtensionsDriverListHead */
	init_list_head(lpb + 0x70);		/* TpmCoreDriverListHead */

	/* Loaded module entry 0: ntoskrnl.exe */
	*(u64 *)(ldr_ntos + 0x30) = ntos_img.load_base;
	*(u64 *)(ldr_ntos + 0x38) = ntos_img.entry_va;
	*(u32 *)(ldr_ntos + 0x40) = (u32)ntos_img.image_size;
	write_unicode_string(&b, ldr_ntos + 0x48, "\\SystemRoot\\system32\\ntoskrnl.exe");
	write_unicode_string(&b, ldr_ntos + 0x58, "ntoskrnl.exe");
	*(u32 *)(ldr_ntos + 0x68) = 0x4000;
	*(u32 *)(ldr_ntos + 0x6c) = 1;
	list_append(lpb + 0x10, ldr_ntos);

	/* Loaded module entry 1: hal.dll (backed by hal_fki.dll) */
	*(u64 *)(ldr_hal + 0x30) = hal_img.load_base;
	*(u64 *)(ldr_hal + 0x38) = hal_img.entry_va;
	*(u32 *)(ldr_hal + 0x40) = (u32)hal_img.image_size;
	write_unicode_string(&b, ldr_hal + 0x48, "\\SystemRoot\\system32\\hal.dll");
	write_unicode_string(&b, ldr_hal + 0x58, "hal.dll");
	*(u32 *)(ldr_hal + 0x68) = 0x4000;
	*(u32 *)(ldr_hal + 0x6c) = 1;
	list_append(lpb + 0x10, ldr_hal);

	/* Boot-start drivers: fki_disk.sys and fastfat.sys (when provided) */
	if (has_disk_drv) {
		u64 ldr_d = bump_alloc(&b, KLDR_ENTRY_SIZE, 16);
		u64 bde_d = bump_alloc(&b, BOOT_DRV_ENTRY_SIZE, 16);
		if (!ldr_d || !bde_d)
			return -ENOMEM;
		*(u64 *)(ldr_d + 0x30) = disk_drv_img.load_base;
		*(u64 *)(ldr_d + 0x38) = disk_drv_img.entry_va;
		*(u32 *)(ldr_d + 0x40) = (u32)disk_drv_img.image_size;
		write_unicode_string(&b, ldr_d + 0x48, "\\SystemRoot\\system32\\drivers\\fki_disk.sys");
		write_unicode_string(&b, ldr_d + 0x58, "fki_disk.sys");
		*(u32 *)(ldr_d + 0x68) = 0x4000;
		*(u32 *)(ldr_d + 0x6c) = 1;
		list_append(lpb + 0x10, ldr_d);

		write_unicode_string(&b, bde_d + 0x10, "system32\\drivers\\fki_disk.sys");
		write_unicode_string(&b, bde_d + 0x20, "\\Registry\\Machine\\System\\CurrentControlSet\\Services\\fki_disk");
		*(u64 *)(bde_d + 0x30) = ldr_d;
		list_append(lpb + 0x30, bde_d);
	}
	if (has_fs_drv) {
		u64 ldr_f = bump_alloc(&b, KLDR_ENTRY_SIZE, 16);
		u64 bde_f = bump_alloc(&b, BOOT_DRV_ENTRY_SIZE, 16);
		if (!ldr_f || !bde_f)
			return -ENOMEM;
		*(u64 *)(ldr_f + 0x30) = fs_drv_img.load_base;
		*(u64 *)(ldr_f + 0x38) = fs_drv_img.entry_va;
		*(u32 *)(ldr_f + 0x40) = (u32)fs_drv_img.image_size;
		write_unicode_string(&b, ldr_f + 0x48, "\\SystemRoot\\system32\\drivers\\fastfat.sys");
		write_unicode_string(&b, ldr_f + 0x58, "fastfat.sys");
		*(u32 *)(ldr_f + 0x68) = 0x4000;
		*(u32 *)(ldr_f + 0x6c) = 1;
		list_append(lpb + 0x10, ldr_f);

		write_unicode_string(&b, bde_f + 0x10, "system32\\drivers\\fastfat.sys");
		write_unicode_string(&b, bde_f + 0x20, "\\Registry\\Machine\\System\\CurrentControlSet\\Services\\Fastfat");
		*(u64 *)(bde_f + 0x30) = ldr_f;
		list_append(lpb + 0x30, bde_f);
	}

	/* NLS tables: use real NLS blobs when provided, else valid minimal fallback */
	a_sz = nls_ansi_data ? ALIGN(nls_ansi_sz, 4096) : 4096;
	o_sz = nls_oem_data  ? ALIGN(nls_oem_sz, 4096)  : 4096;
	u_sz = nls_uni_data  ? ALIGN(nls_uni_sz, 4096)  : 4096;
	nls_total_sz = a_sz + o_sz + u_sz;
	nls_pages = bump_alloc(&b, nls_total_sz, 4096);
	if (!nls_pages)
		return -ENOMEM;

	if (nls_ansi_data) {
		memcpy((void *)nls_pages, nls_ansi_data, nls_ansi_sz);
	} else {
		*(u16 *)(nls_pages + 0x0000) = 0x000D;
		*(u16 *)(nls_pages + 0x0002) = 1252;
		*(u16 *)(nls_pages + 0x0004) = 1;
	}
	if (nls_oem_data) {
		memcpy((void *)(nls_pages + a_sz), nls_oem_data, nls_oem_sz);
	} else {
		*(u16 *)(nls_pages + a_sz + 0x0000) = 0x000D;
		*(u16 *)(nls_pages + a_sz + 0x0002) = 437;
		*(u16 *)(nls_pages + a_sz + 0x0004) = 1;
	}
	if (nls_uni_data) {
		memcpy((void *)(nls_pages + a_sz + o_sz), nls_uni_data, nls_uni_sz);
	} else {
		*(u16 *)(nls_pages + a_sz + o_sz + 0x0000) = 0x000D;
	}
	*(u64 *)(nls_blk + 0x00) = nls_pages;
	*(u64 *)(nls_blk + 0x08) = nls_pages + a_sz;
	*(u64 *)(nls_blk + 0x10) = nls_pages + a_sz + o_sz;
	*(u64 *)(lpb + 0xe0) = nls_blk;

	nls_start_off = nls_pages - NT_HIGH_BASE;
	nls_end_off = nls_start_off + nls_total_sz;

	/* Registry SYSTEM hive (if provided) */
	if (hive_data && hive_sz > 0) {
		if (hive_sz > (NT_PT_POOL_OFF - NT_HIVE_OFF)) {
			nt_logs("nt: SYSTEM hive exceeds 1 MiB slot");
			return -ENOMEM;
		}
		memcpy((void *)NT_HIVE_LOAD_VA, hive_data, hive_sz);
		*(u32 *)(lpb + 0xa4) = (u32)hive_sz;
		*(u64 *)(lpb + 0xa8) = NT_HIVE_LOAD_VA;
		nt_logkv("nt: loaded SYSTEM hive bytes", (u64)hive_sz);
	}

	/* ArcDiskInformation (empty list head so IoInitSystem never sees NULL) */
	*(u64 *)(lpb + 0xe8) = arc_info;

	/* Non-overlapping memory descriptors covering [0 .. nt_ram.size) */
	err = add_mem_desc(&b, lpb, LOADER_MEMORY_DATA, 0, NT_BOOT_DATA_OFF);
	if (!err) err = add_mem_desc(&b, lpb, LOADER_OSLOADER_HEAP, NT_BOOT_DATA_OFF, nls_start_off);
	if (!err) err = add_mem_desc(&b, lpb, LOADER_NLS_DATA, nls_start_off, nls_end_off);
	if (!err) err = add_mem_desc(&b, lpb, LOADER_OSLOADER_HEAP, nls_end_off, NT_NTOS_OFF);
	if (!err) err = add_mem_desc(&b, lpb, LOADER_SYSTEM_CODE, NT_NTOS_OFF, NT_HAL_OFF);
	if (!err) err = add_mem_desc(&b, lpb, LOADER_HAL_CODE, NT_HAL_OFF, NT_DISKDRV_OFF);
	if (!err) err = add_mem_desc(&b, lpb, has_disk_drv ? LOADER_BOOT_DRIVER : LOADER_MEMORY_DATA,
				     NT_DISKDRV_OFF, NT_FSDRV_OFF);
	if (!err) err = add_mem_desc(&b, lpb, has_fs_drv ? LOADER_BOOT_DRIVER : LOADER_MEMORY_DATA,
				     NT_FSDRV_OFF, NT_HIVE_OFF);
	if (!err) err = add_mem_desc(&b, lpb, hive_data ? LOADER_REGISTRY_DATA : LOADER_MEMORY_DATA,
				     NT_HIVE_OFF, NT_PT_POOL_OFF);
	if (!err) err = add_mem_desc(&b, lpb, LOADER_MEMORY_DATA, NT_PT_POOL_OFF, NT_FREE_RAM_OFF);
	if (!err) err = add_mem_desc(&b, lpb, LOADER_FREE, NT_FREE_RAM_OFF, nt_ram.size);
	if (err)
		return err;

	/* Strings & boot options */
	*(u64 *)(lpb + 0xb8) = bump_cstr(&b, "multi(0)disk(0)rdisk(0)partition(1)");
	*(u64 *)(lpb + 0xc0) = bump_cstr(&b, "multi(0)disk(0)rdisk(0)partition(1)");
	*(u64 *)(lpb + 0xc8) = bump_cstr(&b, "\\Windows\\");
	*(u64 *)(lpb + 0xd0) = bump_cstr(&b, "\\Windows\\system32\\");
	*(u64 *)(lpb + 0xd8) = bump_cstr(&b, load_options);

	/* Extension */
	*(u32 *)(ext + 0x00) = LPB_EXT_SIZE;
	if (nt_fb_mem.va && fb_width > 0 && fb_height > 0 && nt_fb_bytes > 0) {
		/*
		 * LOADER_PARAMETER_FRAMEBUFFER at Extension + 0x9d8 (verified against
		 * LiberNT InbvDriverInitialize disassembly): 32bpp BGRA/XRGB linear FB
		 * matching uefifb.sys, framebuf.dll, and scripts/fb2png.py!
		 */
		u64 gop = ext + 0x9d8ULL;
		*(u64 *)(gop + 0x00) = nt_fb_mem.pa;		/* FrameBufferBase */
		*(u32 *)(gop + 0x08) = (u32)nt_fb_bytes;	/* FrameBufferSize */
		*(u32 *)(gop + 0x0c) = (u32)fb_width;		/* HorizontalResolution */
		*(u32 *)(gop + 0x10) = (u32)fb_height;		/* VerticalResolution */
		*(u32 *)(gop + 0x14) = (u32)fb_width;		/* PixelsPerScanLine */
		*(u32 *)(gop + 0x18) = 32U;			/* PixelFormat (bpp) */
		*(u32 *)(gop + 0x1c) = 0x00ff0000U;		/* RedMask */
		*(u32 *)(gop + 0x20) = 0x0000ff00U;		/* GreenMask */
		*(u32 *)(gop + 0x24) = 0x000000ffU;		/* BlueMask */
		*(u32 *)(gop + 0x28) = 0xff000000U;		/* Reserved */
		*(u32 *)(gop + 0x2c) = 96U;			/* Dpi */
	}
	*(u64 *)(lpb + 0xf0) = ext;

	/* Early debug print hook (FrLdrDbgPrint = u.I386.CommonDataArea) */
	hal_disp = pe_find_export(hal_img.load_base, hal_img.image_size, "HalDisplayString");
	*(u64 *)(lpb + 0xf8) = hal_disp;

	nt_loader_block_va = lpb;
	return 0;
}

static void nt_r3_idt_init(void)
{
	struct desc_ptr host_idt;
	const u8 *host_base;
	unsigned int v;

	store_idt(&host_idt);
	host_base = (const u8 *)(unsigned long)host_idt.address;

	for (v = 0; v < 256; v++) {
		u8 *e = nt_r3_idt + v * 16;

		/* Preserve Linux real IST gates for NMI(2), #DF(8), #MC(18) so bare-metal NMIs never triple-fault */
		if ((v == 2 || v == 8 || v == 18) && host_base && (v * 16 + 15) <= host_idt.size) {
			memcpy(e, host_base + v * 16, 16);
			continue;
		}
		{
			u64 addr = (u64)(unsigned long)(nt_r3_idt_stubs + v * 16);
			u8 attr = (v == 3 || v == 0x2c || v == 0x2d) ? 0xee : 0x8e; /* DPL=3 for int3/int2c/int2d */

			*(u16 *)(e + 0)  = (u16)(addr & 0xffffULL);
			*(u16 *)(e + 2)  = 0x10; /* Linux __KERNEL_CS */
			*(u8  *)(e + 4)  = 0;
			*(u8  *)(e + 5)  = attr;
			*(u16 *)(e + 6)  = (u16)((addr >> 16) & 0xffffULL);
			*(u32 *)(e + 8)  = (u32)(addr >> 32);
			*(u32 *)(e + 12) = 0;
		}
	}
	nt_r3_idtr.limit = 256 * 16 - 1;
	nt_r3_idtr.base = (u64)(unsigned long)nt_r3_idt;
}

static int nt_run_kernel(void)
{
	long rc;

	nt_pf_cb_va = 0;
	nt_pf_resolved_cnt = 0;
	nt_r3_syscalls = 0;
	nt_r3_idt_init();
	nt_linux_to_cpu[smp_processor_id()] = &nt_cpu_states[0];
	nt_cpu_states[0].linux_cpu = smp_processor_id();
	nt_cpu_states[0].pf_last_far = 0;
	nt_cpu_states[0].pf_last_rip = 0;
	nt_cpu_states[0].pf_last_esr = 0;
	nt_cpu_states[0].pf_repeat = 0;

	memset(&nt_bind_args, 0, sizeof(nt_bind_args));
	nt_bind_args.abi_version = NT_FKI_ABI_VERSION;
	nt_bind_args.upcall_fn = (u64)(unsigned long)nt_world_upcall;
	nt_bind_args.boot_root_pa = nt_ram.pa + nt_pml4_off;
	nt_bind_args.fn_KeSetTimeIncrement =
		pe_find_export(ntos_img.load_base, ntos_img.image_size, "KeSetTimeIncrement");
	nt_bind_args.fn_KeUpdateSystemTime =
		pe_find_export(ntos_img.load_base, ntos_img.image_size, "KeUpdateSystemTime");
	nt_bind_args.tss_sp0_ptr = (u64)(unsigned long)fki_tss_sp0_ptr();
	nt_bind_args.stop_at_hal_init0 = (u32)stop_at_hal_init0;
	nt_bind_args.stop_at_phase1 = (u32)stop_at_phase1;
	nt_bind_args.has_disk = nt_disk_handle ? 1U : 0U;

	nt_logkv("nt: resolved KeSetTimeIncrement", nt_bind_args.fn_KeSetTimeIncrement);
	nt_logs("nt: binding hal_fki.dll upcall bridge...");
	rc = nt_world_call(nt_hal_bind_va, (unsigned long)&nt_bind_args, 0);
	if (rc != 0) {
		nt_logkv("nt: HalFkiBind failed with rc", (u64)rc);
		return -EIO;
	}

	/* Refresh linux_cr3 captured by nt_world_call */
	nt_bind_args.linux_cr3 = nt_cpu_states[0].w.linux_cr3;
	rc = nt_world_call(nt_hal_bind_va, (unsigned long)&nt_bind_args, 0);
	if (rc != 0)
		return -EIO;

	nt_logs("nt: entering LiberNT amd64 KiSystemStartup(LoaderBlock)...");
	nt_cpu_states[0].w.nt_cr3 = nt_ram.pa + nt_pml4_off;
	rc = nt_world_call(ntos_img.entry_va, (unsigned long)nt_loader_block_va, 0);
	nt_log_flush();
	nt_logkv("nt: KiSystemStartup exited with rc", (u64)rc);
	nt_logkv("nt: milestones bitmask", (u64)nt_milestones);
	nt_logkv("nt: demand page faults resolved", (u64)nt_pf_resolved_cnt);
	nt_logkv("nt: Ring 3 NT syscalls dispatched", (u64)nt_r3_syscalls);
	nt_logkv("nt: KdPrint/HAL lines emitted", (u64)nt_kdprint_lines);
	return rc == 2 ? -EFAULT : 0;
}

static int nt_fb_dump_fn(void *arg)
{
	u64 seq = 0;

	(void)arg;
	while (!fki_thread_should_stop()) {
		if (nt_fb_file && nt_fb_mem.va && nt_fb_bytes) {
			seq++;
			fki_file_pwrite(nt_fb_file, &seq, sizeof(seq), nt_fb_bytes);
			fki_file_pwrite(nt_fb_file, nt_fb_mem.va, (unsigned long)nt_fb_bytes, 0);
			seq++;
			fki_file_pwrite(nt_fb_file, &seq, sizeof(seq), nt_fb_bytes);
		}
		fki_msleep(80);
	}
	return 0;
}

static int nt_ap_fn(void *arg)
{
	struct nt_cpu_state *st = arg;
	long rc;

	nt_linux_to_cpu[smp_processor_id()] = st;
	st->linux_cpu = smp_processor_id();
	fki_thread_wait(&st->ap_start_flag);
	if (fki_thread_should_stop() || atomic_read(&nt_aborted) || !READ_ONCE(st->ap_start_flag))
		return 0;
	smp_rmb();
	st->w.nt_fs_base = st->ap_req.pcr_va;
	st->w.nt_cr3 = st->ap_req.cr3 ? st->ap_req.cr3 : (nt_ram.pa + nt_pml4_off);
	nt_logkv("nt: AP starting KiSystemStartup on NT CPU", st->nt_cpu_idx);
	rc = nt_world_call((unsigned long)st->ap_req.rip, (unsigned long)st->ap_req.rcx, 0);
	nt_logkv("nt: AP exited with rc", (u64)rc);
	return 0;
}

static int nt_async_fn(void *arg)
{
	(void)arg;
	nt_run_kernel();
	if (nt_chan0_open) {
		fki_dom_chan_close(nt_dom, 0);
		nt_chan0_open = 0;
	}
	if (nt_chan1_open) {
		fki_dom_chan_close(nt_dom, 1);
		nt_chan1_open = 0;
	}
	return 0;
}

static void nt_cleanup_all(void)
{
	nt_gpu_exit();
	nt_net_exit();
	if (nt_fb_thread) {
		fki_thread_stop(nt_fb_thread);
		nt_fb_thread = NULL;
	}
	if (nt_dom) {
		fki_dom_winsurf_unregister(nt_dom);
		nt_winsurf_va = NULL;
		nt_winsurf_bytes = 0;
		fki_dom_fb_unregister(nt_dom);
		fki_dom_input_unregister(nt_dom);
	}
	if (nt_resources_live) {
		fki_dom_fault_unregister(nt_dom);
		if (nt_chan0_open) {
			fki_dom_chan_close(nt_dom, 0);
			nt_chan0_open = 0;
		}
		if (nt_chan1_open) {
			fki_dom_chan_close(nt_dom, 1);
			nt_chan1_open = 0;
		}
		nt_window_teardown();
		nt_resources_live = 0;
	}
	if (nt_fb_file)     { fki_file_close(nt_fb_file);     nt_fb_file = NULL; }
	if (nt_input_file)  { fki_file_close(nt_input_file);  nt_input_file = NULL; nt_input_pos = 0; }
	if (nt_fb_mem.va)   {
		if (!nt_fb_is_ivshmem)
			fki_contig_free(&nt_fb_mem);
		nt_fb_mem.va = NULL;
		nt_fb_mem.pa = 0;
		nt_fb_is_ivshmem = 0;
		nt_fb_bytes = 0;
	}
	if (nt_disk_handle) { fki_file_close(nt_disk_handle); nt_disk_handle = NULL; nt_disk_size = 0; }
	if (fs_drv_blob)    { fki_blob_put(fs_drv_blob);    fs_drv_blob = NULL;   has_fs_drv = 0; }
	if (disk_drv_blob)  { fki_blob_put(disk_drv_blob);  disk_drv_blob = NULL; has_disk_drv = 0; }
	if (nls_uni_blob)  { fki_blob_put(nls_uni_blob);  nls_uni_blob = NULL;  nls_uni_data = NULL; }
	if (nls_oem_blob)  { fki_blob_put(nls_oem_blob);  nls_oem_blob = NULL;  nls_oem_data = NULL; }
	if (nls_ansi_blob) { fki_blob_put(nls_ansi_blob); nls_ansi_blob = NULL; nls_ansi_data = NULL; }
	if (hive_blob)     { fki_blob_put(hive_blob);     hive_blob = NULL;     hive_data = NULL; }
	if (hal_blob)      { fki_blob_put(hal_blob);      hal_blob = NULL; }
	if (ntos_blob)     { fki_blob_put(ntos_blob);     ntos_blob = NULL; }
	if (nt_dom)        { fki_domain_destroy(nt_dom);  nt_dom = NULL; }
}

static int __init nt_init(void)
{
	const void *ntos_data = NULL, *hal_data = NULL;
	const void *disk_drv_data = NULL, *fs_drv_data = NULL;
	unsigned long ntos_sz = 0, hal_sz = 0, disk_drv_sz = 0, fs_drv_sz = 0;
	u64 ntos_img_sz = 0, hal_img_sz = 0, disk_drv_img_sz = 0, fs_drv_img_sz = 0;
	unsigned int resolved = 0;
	const char *missing = NULL;
	struct fki_domain_cfg dcfg = {
		.name = "nt",
		.num_chans = 2,
		.enable_net = 1,
		.enable_hostcall = 1,
	};
	int err;

	if (fki_version() != FKI_VERSION) {
		nt_logs("nt: FKI version mismatch");
		return -EINVAL;
	}
	if (!(fki_caps() & FKI_CAP_MULTIDOMAIN)) {
		nt_logs("nt: fki.ko does not support multi-domain");
		return -EOPNOTSUPP;
	}

	nt_dom = fki_domain_create(&dcfg);
	if (IS_ERR(nt_dom)) {
		err = PTR_ERR(nt_dom);
		nt_dom = NULL;
		nt_logkv("nt: fki_domain_create failed", (u64)(long)err);
		return err;
	}

	err = fki_blob_get(image, &ntos_data, &ntos_sz, &ntos_blob);
	if (err) {
		nt_logkv("nt: fki_blob_get(ntoskrnl) failed", (u64)(long)err);
		nt_cleanup_all();
		return err;
	}
	err = fki_blob_get(hal, &hal_data, &hal_sz, &hal_blob);
	if (err) {
		nt_logkv("nt: fki_blob_get(hal_fki) failed", (u64)(long)err);
		nt_cleanup_all();
		return err;
	}
	if (hal_blob) { /* already loaded */ }
	if (disk_drv && disk_drv[0]) {
		err = fki_blob_get(disk_drv, &disk_drv_data, &disk_drv_sz, &disk_drv_blob);
		if (err) { nt_logkv("nt: fki_blob_get(disk_drv) failed", (u64)(long)err); nt_cleanup_all(); return err; }
	}
	if (fs_drv && fs_drv[0]) {
		err = fki_blob_get(fs_drv, &fs_drv_data, &fs_drv_sz, &fs_drv_blob);
		if (err) { nt_logkv("nt: fki_blob_get(fs_drv) failed", (u64)(long)err); nt_cleanup_all(); return err; }
	}
	if (hive && hive[0]) {
		err = fki_blob_get(hive, &hive_data, &hive_sz, &hive_blob);
		if (err) {
			nt_logkv("nt: fki_blob_get(hive) failed", (u64)(long)err);
			nt_cleanup_all();
			return err;
		}
	}
	if (nls_ansi && nls_ansi[0]) {
		err = fki_blob_get(nls_ansi, &nls_ansi_data, &nls_ansi_sz, &nls_ansi_blob);
		if (err) { nt_cleanup_all(); return err; }
	}
	if (nls_oem && nls_oem[0]) {
		err = fki_blob_get(nls_oem, &nls_oem_data, &nls_oem_sz, &nls_oem_blob);
		if (err) { nt_cleanup_all(); return err; }
	}
	if (nls_uni && nls_uni[0]) {
		err = fki_blob_get(nls_uni, &nls_uni_data, &nls_uni_sz, &nls_uni_blob);
		if (err) { nt_cleanup_all(); return err; }
	}
	if (disk && disk[0]) {
		nt_disk_handle = fki_file_open(disk, 1, &nt_disk_size);
		if (!nt_disk_handle) {
			nt_logs("nt: fki_file_open(disk) failed");
			nt_cleanup_all();
			return -ENOENT;
		}
		nt_logkv("nt: paravirtual disk opened, bytes", nt_disk_size);
	}
	if (fb_width > 0 && fb_height > 0) {
		u64 fb_sz = ((u64)fb_width * (u64)fb_height * 4ULL + 4095ULL) & ~4095ULL;
		nt_fb_is_ivshmem = 0;
		if (fb_sz <= FKI_IVSHMEM_NT_FB_MAX &&
		    fki_ivshmem_slice(FKI_IVSHMEM_NT_FB_OFF, (unsigned long)fb_sz,
				      &nt_fb_mem.pa, &nt_fb_mem.va) == 0) {
			nt_fb_mem.size = (unsigned long)fb_sz;
			nt_fb_is_ivshmem = 1;
			nt_logs("nt: GOP linear framebuffer backed by IVSHMEM zero-copy host RAM!");
		} else {
			err = fki_contig_alloc((unsigned long)fb_sz, &nt_fb_mem);
			if (err) {
				nt_logkv("nt: fki_contig_alloc(fb) failed", (u64)(long)err);
				nt_cleanup_all();
				return err;
			}
		}
		memset(nt_fb_mem.va, 0, (size_t)fb_sz);
		nt_fb_bytes = (u64)fb_width * (u64)fb_height * 4ULL;
		nt_logkv("nt: GOP linear framebuffer phys", nt_fb_mem.pa);
		nt_logkv("nt: GOP linear framebuffer bytes", nt_fb_bytes);
		fki_dom_fb_register(nt_dom, "fki-nt-fb", nt_fb_mem.pa, (unsigned long)fb_sz,
				    (unsigned int)fb_width, (unsigned int)fb_height,
				    (unsigned int)fb_width * 4U, 32U);
		if (fki_dom_winsurf_register(nt_dom, "fki-nt-winsurf", 64UL * 1024UL * 1024UL) == 0) {
			nt_winsurf_va = fki_dom_winsurf_va(nt_dom, &nt_winsurf_bytes);
			nt_logkv("nt: per-window surface pool registered, bytes", (u64)nt_winsurf_bytes);
		} else {
			nt_logs("nt: warning: fki-nt-winsurf registration failed");
		}
		if (fb_dump && fb_dump[0]) {
			fki_u64 dummy = 0;
			nt_fb_file = fki_file_open(fb_dump, 1, &dummy);
			if (nt_fb_file)
				nt_logs("nt: framebuffer dump file opened");
			else
				nt_logs("nt: warning: failed to open fb_dump file");
		}
	}
	if (input_in && input_in[0]) {
		fki_u64 dummy = 0;
		nt_input_pos = 0;
		nt_input_file = fki_file_open(input_in, 0, &dummy);
		if (nt_input_file)
			nt_logs("nt: HID input_in file opened");
		else
			nt_logs("nt: warning: failed to open input_in file");
	}

	err = pe_probe(ntos_data, ntos_sz, &ntos_img_sz);
	if (!err)
		err = pe_probe(hal_data, hal_sz, &hal_img_sz);
	if (!err && disk_drv_data)
		err = pe_probe(disk_drv_data, disk_drv_sz, &disk_drv_img_sz);
	if (!err && fs_drv_data)
		err = pe_probe(fs_drv_data, fs_drv_sz, &fs_drv_img_sz);
	if (err) {
		nt_logs("nt: invalid PE32+ image");
		nt_cleanup_all();
		return err;
	}
	if (ntos_img_sz > (NT_HAL_OFF - NT_NTOS_OFF) ||
	    hal_img_sz > (NT_DISKDRV_OFF - NT_HAL_OFF) ||
	    disk_drv_img_sz > (NT_FSDRV_OFF - NT_DISKDRV_OFF) ||
	    fs_drv_img_sz > (NT_HIVE_OFF - NT_FSDRV_OFF)) {
		nt_logs("nt: PE32+ images exceed reserved layout slots");
		nt_cleanup_all();
		return -ENOMEM;
	}

	err = nt_window_setup((unsigned long)ram_mb << 20);
	if (err) {
		nt_cleanup_all();
		return err;
	}

	err = pe_load(ntos_data, ntos_sz, NT_NTOS_LOAD_VA, &ntos_img);
	if (!err)
		err = pe_load(hal_data, hal_sz, NT_HAL_LOAD_VA, &hal_img);
	if (!err && disk_drv_data) {
		err = pe_load(disk_drv_data, disk_drv_sz, NT_DISKDRV_LOAD_VA, &disk_drv_img);
		if (!err) has_disk_drv = 1;
	}
	if (!err && fs_drv_data) {
		err = pe_load(fs_drv_data, fs_drv_sz, NT_FSDRV_LOAD_VA, &fs_drv_img);
		if (!err) has_fs_drv = 1;
	}
	if (err) {
		nt_logkv("nt: pe_load failed", (u64)(long)err);
		nt_window_teardown();
		nt_cleanup_all();
		return err;
	}

	nt_logkv("nt: ntoskrnl.exe base", ntos_img.load_base);
	nt_logkv("nt: ntoskrnl.exe entry (KiSystemStartup)", ntos_img.entry_va);
	nt_logkv("nt: ntoskrnl.exe SizeOfImage", ntos_img.image_size);
	nt_logkv("nt: hal_fki.dll base", hal_img.load_base);

	err = pe_resolve_imports(ntos_img.load_base, ntos_img.image_size,
				 hal_img.load_base, hal_img.image_size,
				 &resolved, &missing);
	if (err) {
		nt_logkv("nt: pe_resolve_imports failed", (u64)(long)err);
		if (missing)
			nt_logs(missing);
		nt_window_teardown();
		nt_cleanup_all();
		return err;
	}
	nt_logkv("nt: resolved ntoskrnl imports", (u64)resolved);

	if (has_disk_drv) {
		unsigned int dr = 0;
		err = pe_resolve_imports2(disk_drv_img.load_base, disk_drv_img.image_size,
					  ntos_img.load_base, ntos_img.image_size,
					  hal_img.load_base, hal_img.image_size, &dr, &missing);
		if (err) {
			nt_logkv("nt: fki_disk.sys import failed", (u64)(long)err);
			if (missing) nt_logs(missing);
			nt_window_teardown(); nt_cleanup_all(); return err;
		}
		nt_logkv("nt: loaded fki_disk.sys, resolved imports", (u64)dr);
	}
	if (has_fs_drv) {
		unsigned int fr = 0;
		err = pe_resolve_imports2(fs_drv_img.load_base, fs_drv_img.image_size,
					  ntos_img.load_base, ntos_img.image_size,
					  hal_img.load_base, hal_img.image_size, &fr, &missing);
		if (err) {
			nt_logkv("nt: fastfat.sys import failed", (u64)(long)err);
			if (missing) nt_logs(missing);
			nt_window_teardown(); nt_cleanup_all(); return err;
		}
		nt_logkv("nt: loaded fastfat.sys, resolved imports", (u64)fr);
	}

	nt_hal_bind_va = pe_find_export(hal_img.load_base, hal_img.image_size, "HalFkiBind");
	if (!nt_hal_bind_va) {
		nt_logs("nt: HalFkiBind export missing in hal_fki.dll");
		nt_window_teardown();
		nt_cleanup_all();
		return -ENOENT;
	}

	err = nt_build_loader_block();
	if (err) {
		nt_window_teardown();
		nt_cleanup_all();
		return err;
	}

	fki_icache_flush(NT_HIGH_BASE, NT_PT_POOL_OFF);
	fki_dom_input_register(nt_dom, "fki-nt-input");
	if (nt_net_init() != 0)
		nt_logs("nt: warning: nt_net_init failed");
	nt_gpu_init();
	fki_dom_chan_open(nt_dom, 0);
	nt_chan0_open = 1;
	if (fki_dom_chan_open(nt_dom, 1) == 0)
		nt_chan1_open = 1;
	err = fki_dom_fault_register(nt_dom, NT_FAULT_LO, NT_FAULT_HI, nt_fault_handler);
	if (err) {
		nt_logkv("nt: fki_dom_fault_register failed", (u64)(long)err);
		fki_dom_chan_close(nt_dom, 0);
		nt_chan0_open = 0;
		nt_window_teardown();
		nt_cleanup_all();
		return err;
	}
	nt_resources_live = 1;

	if (nt_fb_file && nt_fb_mem.va && nt_fb_bytes) {
		int fb_cpu = (cpu >= 0) ? cpu : 0;
		nt_fb_thread = fki_dom_thread_start(nt_dom, nt_fb_dump_fn, NULL, fb_cpu, "nt-fbdump");
		if (!nt_fb_thread)
			nt_logs("nt: warning: failed to start nt-fbdump thread");
	}

	/* Initialize per-CPU structures and determine SMP vCPU count */
	memset(nt_cpu_states, 0, sizeof(nt_cpu_states));
	memset(nt_linux_to_cpu, 0, sizeof(nt_linux_to_cpu));
	{
		int i, want;
		if (ncpus > 0)
			want = ncpus;
		else if (async && cpu >= 0 && (int)num_online_cpus() > cpu)
			want = (int)num_online_cpus() - cpu;
		else
			want = 1;
		if (want < 1) want = 1;
		if (want > NT_MAX_CPUS) want = NT_MAX_CPUS;
		nt_ncpus = 0;
		for (i = 0; i < want; i++) {
			int lcpu = (cpu >= 0) ? (cpu + i) : 0;
			if (i > 0 && (lcpu >= nr_cpu_ids || !cpu_online(lcpu)))
				break;
			nt_cpu_states[i].nt_cpu_idx = (u32)i;
			nt_cpu_states[i].linux_cpu = lcpu;
			nt_cpu_states[i].r3_syscall_entry = (u64)(unsigned long)nt_r3_syscall_entries[i];
			nt_cpu_states[i].exc_stack_top = (u64)(unsigned long)(nt_cpu_states[i].exc_stack + NT_EXC_STACK_SZ);
			if (lcpu >= 0 && lcpu < 256)
				nt_linux_to_cpu[lcpu] = &nt_cpu_states[i];
			nt_ncpus++;
		}
		if (nt_ncpus < 1)
			nt_ncpus = 1;
		nt_logkv("nt: configured SMP vCPUs", (u64)nt_ncpus);
	}

	atomic_set(&nt_aborted, 0);
	if (async) {
		int i;
		for (i = 1; i < nt_ncpus; i++) {
			char tname[16];
			snprintf(tname, sizeof(tname), "nt-cpu%d", i);
			nt_cpu_states[i].kthread = fki_dom_thread_start(
				nt_dom, nt_ap_fn, &nt_cpu_states[i],
				nt_cpu_states[i].linux_cpu, tname);
			if (!nt_cpu_states[i].kthread) {
				nt_logkv("nt: warning: failed to pre-spawn AP", (u64)i);
				nt_ncpus = i;
				break;
			}
		}
		nt_run_thread = fki_dom_thread_start(nt_dom, nt_async_fn, NULL, cpu, "nt-cpu0");
		if (!nt_run_thread) {
			nt_logs("nt: failed to start async thread");
			for (i = 1; i < nt_ncpus; i++) {
				if (nt_cpu_states[i].kthread) {
					fki_thread_stop(nt_cpu_states[i].kthread);
					nt_cpu_states[i].kthread = NULL;
				}
			}
			nt_cleanup_all();
			return -ENOMEM;
		}
		nt_cpu_states[0].kthread = nt_run_thread;
		nt_logs("nt: running asynchronously");
		return 0;
	}

	err = nt_run_kernel();
	nt_cleanup_all();
	return err;
}

static void __exit nt_exit(void)
{
	int i;
	nt_abort_all();
	for (i = 1; i < nt_ncpus; i++) {
		if (nt_cpu_states[i].kthread) {
			WRITE_ONCE(nt_cpu_states[i].ipi_wake, 1U);
			smp_mb();
			fki_dom_kick_cpu(nt_dom, nt_cpu_states[i].linux_cpu);
			fki_thread_stop(nt_cpu_states[i].kthread);
			nt_cpu_states[i].kthread = NULL;
		}
	}
	if (nt_run_thread) {
		WRITE_ONCE(nt_cpu_states[0].ipi_wake, 1U);
		smp_mb();
		fki_dom_kick_cpu(nt_dom, cpu);
		fki_thread_stop(nt_run_thread);
		nt_run_thread = NULL;
	}
	nt_cleanup_all();
}

module_init(nt_init);
module_exit(nt_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Hosted x86_64 Windows NT (LiberNT) PE32+ co-kernel loader");
