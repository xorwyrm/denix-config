/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
#ifndef FKI_SURFACE_H
#define FKI_SURFACE_H
/* Separate from the userspace-mapped pool. Only XnuHost can publish page
 * numbers. Linux claims a specific generation until dma_buf.release. */
#define FKI_LEASE_SLOTS 63u
#define FKI_LEASE_PAGES 2044u
#define FKI_OFFER(seq) (((seq) << 2) | 1ULL)
#define FKI_READING(seq) (((seq) << 2) | 2ULL)
struct fki_surface_lease {
    uint64_t token;
    uint32_t count, reserved;
    uint32_t pfns[FKI_LEASE_PAGES];
};
struct fki_surface_request {
    uint64_t sequence;
    uint32_t slot, pages;
};
#if defined(__linux__)
#define FKI_SURFACE_IMPORT _IOW(FKI_FB_IOC_MAGIC, 4, struct fki_surface_request)
#define FKI_SURFACE_AVAILABLE _IO(FKI_FB_IOC_MAGIC, 5)
#endif
#endif
