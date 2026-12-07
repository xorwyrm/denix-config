/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared between fki's own files (not part of the interface in fki.h). */
#ifndef FKI_INTERNAL_H
#define FKI_INTERNAL_H

#include <linux/atomic.h>
#include <linux/list.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/threads.h>

struct fki_chan_set;
struct fki_hc_dev;
struct fki_fb_dev;
struct fki_input_dev;
struct fki_winsurf_dev;

struct fki_domain {
	struct list_head link;
	char name[16];
	bool is_default;
	int cpu_map[NR_CPUS];
	int num_cpus;				/* 0 = inherit global cpu_list / all online */
	struct task_struct *idle_task[NR_CPUS];
	atomic_t event_bits;
	struct net_device *netdev;
	struct sk_buff_head net_rxq;
	struct fki_chan_set *chans;
	struct fki_hc_dev *hc;
	struct fki_fb_dev *fb;
	struct fki_input_dev *inp;
	struct fki_winsurf_dev *winsurf;
};

/* Run fn(arg) where Linux may run it (a Linux-compliant stack), keeping the caller's exception mask. */
void fki_linux_runs_ext(void (*fn)(void *), void *arg);

/* Architecture backend hooks (fki_x86.c / fki_arm64.c). */
int fki_arch_init(void);
void fki_arch_exit(void);
void fki_arch_linux_runs(void (*fn)(void *), void *arg);
void fki_fpsimd_forget(void);
void fki_arch_leave_mm(void);
int fki_arch_cpu_mpidr(int phys_cpu, fki_u64 *mpidr);
int fki_arch_fault_register(struct fki_domain *dom, unsigned long lo, unsigned long hi,
			    int (*handler)(unsigned long far, unsigned long esr, void *regs));
void fki_arch_fault_unregister(struct fki_domain *dom);

/* The page of the foreign kernel's contiguous memory at pa, with a reference; NULL for any other address. */
struct page *fki_foreign_page(unsigned long pa);
int fki_foreign_held(unsigned long pa);

int fki_cpu_map(int cpu);
int fki_dom_cpu_map(struct fki_domain *dom, int cpu);

struct fki_hc_dev *fki_hc_create(struct fki_domain *dom, const char *devname);
void fki_hc_destroy(struct fki_hc_dev *hc);
long fki_hc_call(struct fki_hc_dev *hc, const void *req, unsigned long len, void *reply, unsigned long max);

struct fki_chan_set *fki_chans_create(struct fki_domain *dom, const char *prefix, unsigned int count);
void fki_chans_destroy(struct fki_chan_set *cs);

/* Raise host events (fki.h: FKI_EVENT_*), from any Linux context. */
void fki_event_raise(unsigned int events);
void fki_dom_event_raise(struct fki_domain *dom, unsigned int events);

/* Optional QEMU IVSHMEM zero-copy shared RAM backend (Milestone 10). */
void fki_ivshmem_init(void);
void fki_ivshmem_exit(void);
#endif
