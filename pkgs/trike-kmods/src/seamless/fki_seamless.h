/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Shared Seamless Wayland Integration ABI & Control Protocol (Milestone 5).
 *
 * Used by:
 *   - fki.ko        (/dev/fki-xnu-fb, /dev/fki-nt-fb, /dev/fki-xnu-input, /dev/fki-nt-input)
 *   - trikernel-wl  (Linux Wayland xdg-shell client)
 *   - nt-seamless   (LiberNT Win32 headless window manager over \Device\FkiChan1)
 *   - xnu-seamless  (macOS Tahoe headless window manager over /dev/xnu-chan1)
 */
#ifndef FKI_SEAMLESS_H
#define FKI_SEAMLESS_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/ioctl.h>
#else
#include <stdint.h>
#ifdef __linux__
#include <sys/ioctl.h>
#endif
#endif

/* Zero-copy linear framebuffer metadata returned by FKI_FB_GET_INFO */
struct fki_fb_info {
	uint32_t width;
	uint32_t height;
	uint32_t stride;	/* bytes per scanline (width * 4 for BGRA32/XRGB32) */
	uint32_t bpp;		/* bits per pixel (32) */
	uint64_t size;		/* total mapped framebuffer bytes (page-aligned >= stride * height) */
	uint64_t pa;		/* physical address of contiguous framebuffer */
};

/* Shared per-window surface pool metadata returned by FKI_WINSURF_GET_INFO (Milestone 9) */
struct fki_winsurf_info {
	uint64_t size;		/* total mapped per-window surface pool bytes */
};

#define FKI_WINSURF_POOL_BYTES (64ULL * 1024ULL * 1024ULL)

#if defined(__KERNEL__) || defined(__linux__)
#define FKI_FB_IOC_MAGIC     'F'
#define FKI_FB_GET_INFO      _IOR(FKI_FB_IOC_MAGIC, 1, struct fki_fb_info)
#define FKI_WINSURF_GET_INFO _IOR(FKI_FB_IOC_MAGIC, 2, struct fki_winsurf_info)
#endif

/* Binary surface upload framing over XNU console mux ("@FKIS:" + hdr + payload) */
#define FKI_XNU_SURF_PREFIX     "@FKIS:"
#define FKI_XNU_SURF_PREFIX_LEN 6
#define FKI_XNU_SURF_RAW        0U
#define FKI_XNU_SURF_RLE32      1U

struct fki_xnu_surf_hdr {
	uint32_t offset;	/* byte offset inside /dev/fki-xnu-winsurf */
	uint32_t length;	/* byte length of payload following this header */
	uint32_t flags;		/* FKI_XNU_SURF_RAW or FKI_XNU_SURF_RLE32 */
	uint32_t reserved;
};

/*
 * Wire-compatible 8-byte live HID input event written to /dev/fki-{xnu,nt}-input
 * (identical to scripts/xnu-input.py, XnuInput.kext, and fki_disk.sys).
 */
struct fki_input_event {
	uint16_t type;		/* EV_SYN=0, EV_KEY=1, EV_REL=2, EV_ABS=3 */
	uint16_t code;		/* Linux input-event-codes.h */
	int32_t  value;		/* 0/1 for key, 0..32767 for ABS_X/ABS_Y */
};

#define FKI_EV_SYN        0
#define FKI_EV_KEY        1
#define FKI_EV_REL        2
#define FKI_EV_ABS        3
#define FKI_SYN_REPORT    0
#define FKI_ABS_X         0
#define FKI_ABS_Y         1
#define FKI_REL_WHEEL     8
#define FKI_BTN_LEFT      0x110
#define FKI_BTN_RIGHT     0x111
#define FKI_BTN_MIDDLE    0x112
#define FKI_ABS_MAX       32767

/*
 * Channel 1 line-oriented control protocol (/dev/xnu-chan1, /dev/fki-nt-chan1):
 *
 * Guest -> Host:
 *   HELLO <os> <canvas_w> <canvas_h>\n
 *   WIN_SYNC <seq> <count>\n
 *   W <id_hex> <canvas_x> <canvas_y> <w> <h> <focused> <pid> <title>\n
 *   END\n
 *   ACK <op> <detail>\n
 *
 * Host -> Guest:
 *   LAUNCH <cmd_or_app>\n
 *   FOCUS <id_hex>\n
 *   RESIZE <id_hex> <w> <h>\n
 *   CLOSE <id_hex>\n
 *   PING\n
 *
 * Bidirectional (Milestone 6):
 *   CLIP_SYNC <gen> <src> <b64_utf8>\n    (3-way live clipboard sync; src = linux|macos|nt)
 *   FS_REQ <id> <b64_req>\n               (macOS loopback NFSv3 -> trikernel-wl -> trikernel-fsd)
 *   FS_RESP <id> <b64_resp>\n             (trikernel-fsd -> trikernel-wl -> macOS loopback NFSv3)
 *
 * Host -> Guest Unified Theme Sync (Milestone 7, Linux is source of truth):
 *   THEME_SYNC <dark=1|0> <accent_hex>\n  (Broadcast live from Linux -> macOS Tahoe & LiberNT)
 *   ACK THEME_SYNC <os> <dark>\n          (Guest -> Host confirmation after live repaint)
 *
 * For XNU console-mux transport, guest stdout lines prefixed with "@FKI1:" are
 * stripped and routed by xnu.ko directly onto /dev/xnu-chan1.
 */
#define FKI_CHAN1_MUX_PREFIX "@FKI1:"
#define FKI_CHAN1_MUX_PREFIX_LEN 6

#define FKI_SEAMLESS_MAX_WINS 32
#define FKI_SEAMLESS_TITLE_MAX 128
#define FKI_CLIP_MAX_BYTES 16384
#define FKI_THEME_STATE_PATH "/run/trikernel-theme"

/* Per-window role / surface kind (Milestone 9) */
#define FKI_WIN_KIND_TOP 0	/* Top-level window (xdg_toplevel) */
#define FKI_WIN_KIND_DLG 1	/* Owned dialog (xdg_toplevel + xdg_toplevel_set_parent) */
#define FKI_WIN_KIND_POP 2	/* Menu / dropdown / tooltip (wl_subsurface at rel_x, rel_y) */

struct fki_seamless_win {
	uint64_t id;
	uint64_t parent_id;
	uint32_t kind;		/* FKI_WIN_KIND_TOP / DLG / POP */
	int32_t  x;		/* guest desktop X (for HID input mapping ONLY) */
	int32_t  y;		/* guest desktop Y (for HID input mapping ONLY) */
	int32_t  w;
	int32_t  h;
	uint64_t surf_off;	/* byte offset in /dev/fki-<dom>-winsurf (UINT64_MAX = legacy fb crop) */
	uint32_t surf_stride;	/* bytes per scanline in winsurf slot */
	uint32_t has_alpha;	/* 1 = valid premultiplied ARGB8888, 0 = force opaque XRGB */
	uint32_t dirty_seq;	/* incremented whenever guest updates surface pixels */
	int32_t  focused;
	uint32_t pid;
	char     title[FKI_SEAMLESS_TITLE_MAX];
};

/*
 * Shared Host Filesystem RPC (Milestone 6B):
 *   - LiberNT H:\ (\Device\FkiHostFs): sent directly via fki_dom_hostcall() -> /dev/fki-nt-hostcall -> trikernel-fsd
 *   - macOS /Host (loopback NFSv3):    forwarded via @FKI1:FS_REQ -> trikernel-wl -> /run/trikernel-fsd.sock -> trikernel-fsd
 */
#define FKI_FSD_SOCK_PATH "/run/trikernel-fsd.sock"
#define FKI_FS_MAGIC      0x4653464bU /* "KFSF" */
#define FKI_FS_MAX_PATH   256
#define FKI_FS_MAX_DATA   16384

enum fki_fs_op {
	FKI_FS_OP_STAT    = 1,
	FKI_FS_OP_READ    = 2,
	FKI_FS_OP_WRITE   = 3,
	FKI_FS_OP_CREATE  = 4,
	FKI_FS_OP_TRUNC   = 5,
	FKI_FS_OP_UNLINK  = 6,
	FKI_FS_OP_RENAME  = 7,
	FKI_FS_OP_READDIR = 8,
	FKI_FS_OP_STATFS  = 9,
};

/* POSIX-style status codes returned in fki_fs_resp.err (0 = success) */
#define FKI_FS_OK        0
#define FKI_FS_ENOENT    2
#define FKI_FS_EIO       5
#define FKI_FS_EACCES    13
#define FKI_FS_EEXIST    17
#define FKI_FS_ENOTDIR   20
#define FKI_FS_EISDIR    21
#define FKI_FS_EINVAL    22
#define FKI_FS_ENOSPC    28
#define FKI_FS_ENOTEMPTY 39

/* Create disposition flags in fki_fs_req.flags for FKI_FS_OP_CREATE */
#define FKI_FS_CREATE_DIR      (1U << 0)
#define FKI_FS_CREATE_TRUNC    (1U << 1)
#define FKI_FS_CREATE_EXCL     (1U << 2)
#define FKI_FS_CREATE_OPEN_ONLY (1U << 3)

struct fki_fs_stat {
	uint64_t ino;
	uint64_t size;
	uint64_t mtime_ns;
	uint64_t atime_ns;
	uint64_t ctime_ns;
	uint32_t mode;		/* POSIX st_mode (S_IFREG / S_IFDIR | perms) */
	uint32_t is_dir;
};

struct fki_fs_dirent {
	uint64_t ino;
	uint64_t size;
	uint64_t mtime_ns;
	uint32_t is_dir;
	uint32_t name_len;
	char     name[256];
};

struct fki_fs_req {
	uint32_t magic;
	uint32_t op;
	uint32_t flags;
	uint32_t data_len;
	uint64_t offset;
	uint64_t req_len;	/* bytes to read / new size for trunc / dir index for readdir */
	char     path[FKI_FS_MAX_PATH];
	char     path2[FKI_FS_MAX_PATH];
	/* Followed by data_len bytes of payload for FKI_FS_OP_WRITE */
};

struct fki_fs_resp {
	uint32_t magic;
	int32_t  err;		/* 0 or positive FKI_FS_E* */
	uint32_t data_len;	/* bytes following this header */
	uint32_t count;		/* dirent count for READDIR, or eof flag in flags */
	uint32_t flags;		/* bit 0 = EOF */
	uint32_t reserved;
	struct fki_fs_stat st;
	uint64_t total_bytes;	/* STATFS */
	uint64_t free_bytes;	/* STATFS */
	/* Followed by data_len bytes (file data for READ, or count * fki_fs_dirent for READDIR) */
};

/* ---- Zero-Copy IVSHMEM Direct Host Wayland ABI (Milestone 10) ---- */
#define FKI_IVSHMEM_PCI_VENDOR     0x1af4U
#define FKI_IVSHMEM_PCI_DEVICE     0x1110U
#define FKI_IVSHMEM_TOTAL_BYTES    (256ULL * 1024ULL * 1024ULL)
#define FKI_IVSHMEM_MAGIC          0x56494B46U /* "FKIV" */
#define FKI_IVSHMEM_VERSION        1U

/* Fixed 16 MiB-aligned slices inside the 256 MiB IVSHMEM BAR2 */
#define FKI_IVSHMEM_HDR_OFF        0x00000000ULL /* 16 MiB: header + reserved */
#define FKI_IVSHMEM_NT_FB_OFF      0x01000000ULL /* 16 MiB: LiberNT GOP linear FB (up to 2560x1440x4) */
#define FKI_IVSHMEM_NT_FB_MAX      0x01000000ULL
#define FKI_IVSHMEM_NT_WS_OFF      0x02000000ULL /* 64 MiB: LiberNT /dev/fki-nt-winsurf */
#define FKI_IVSHMEM_XNU_WS_OFF     0x06000000ULL /* 64 MiB: macOS /dev/fki-xnu-winsurf */
#define FKI_IVSHMEM_XNU_FB_OFF     0x0A000000ULL /* 16 MiB: macOS FB fallback (optional) */
#define FKI_IVSHMEM_GPU_OFF        0x0B000000ULL /* 80 MiB: Trike-GPU paravirtual Vulkan RPC */
#define FKI_IVSHMEM_GPU_SIZE       0x05000000ULL
#define FKI_IVSHMEM_GPU_HEAP_OFF   0x10000000ULL /* 256 MiB: Zero-Copy Ring-3 GPU Staging Heap (in 512 MiB IVSHMEM) */
#define FKI_IVSHMEM_GPU_HEAP_SIZE  0x10000000ULL
#define FKI_GPU_HEAP_PER_SLOT      0x04000000ULL /* 64 MiB per direct client slot */

/* ---- Trike-GPU Paravirtual Vulkan over IVSHMEM/FKI ---- */
#define FKI_GPU_SHM_MAGIC          0x5550474BU /* "KGPU" */
#define FKI_GPU_SHM_VERSION        1U
#define FKI_GPU_MAX_SLOTS          4U
#define FKI_GPU_SLOT_STRIDE        0x01000000ULL /* 16 MiB per concurrent RPC slot */
#define FKI_GPU_SLOT_HDR_BYTES     64U
#define FKI_GPU_MAX_PAYLOAD        (FKI_GPU_SLOT_STRIDE - FKI_GPU_SLOT_HDR_BYTES)
#define FKI_GPU_SLOTS_OFF          0x00001000ULL /* slots start +4 KiB inside GPU slice */

#define FKI_GPU_SLOT_IDLE          0U
#define FKI_GPU_SLOT_REQ           1U
#define FKI_GPU_SLOT_RESP          2U

#define FKI_GPU_FLAG_DISCONNECT    1U

struct fki_gpu_shm_hdr {
	uint32_t magic;
	uint32_t version;
	volatile uint32_t host_ready;
	uint32_t num_slots;
	uint32_t slot_stride;
	uint32_t reserved[11];
};

struct fki_gpu_slot_hdr {
	volatile uint32_t state;      /* FKI_GPU_SLOT_* */
	uint32_t client_id;
	uint32_t req_len;
	uint32_t resp_len;
	int32_t  status;
	uint32_t flags;               /* FKI_GPU_FLAG_* */
	uint32_t reserved[10];
};

/* Framed control/input relay protocol over virtio-serial ("trikernel-ctl") */
#define FKI_RELAY_MAGIC            0x52494B46U /* "FKIR" */
#define FKI_RELAY_DOM_MACOS        0U
#define FKI_RELAY_DOM_NT           1U
#define FKI_RELAY_DOM_SYS          2U

#define FKI_RELAY_MSG_DOM_INFO     1U /* guest -> host: struct fki_relay_dom_info */
#define FKI_RELAY_MSG_CHAN_LINE    2U /* bidirectional: raw text line */
#define FKI_RELAY_MSG_INPUT        3U /* host -> guest: struct fki_input_event[] */
#define FKI_RELAY_MSG_SHUTDOWN     4U /* host -> guest: clean guest shutdown */
#define FKI_RELAY_MSG_HELLO_HOST   5U /* host -> guest: host connected, send DOM_INFO + PING */

struct fki_relay_hdr {
	uint32_t magic;
	uint8_t  dom;
	uint8_t  kind;
	uint16_t flags;
	uint32_t len;
};

struct fki_relay_dom_info {
	uint32_t fb_width;
	uint32_t fb_height;
	uint32_t fb_stride;
	uint32_t fb_bpp;
	uint64_t fb_size;
	uint64_t fb_ivshmem_off;      /* UINT64_MAX if not in IVSHMEM */
	uint64_t winsurf_size;
	uint64_t winsurf_ivshmem_off; /* UINT64_MAX if not in IVSHMEM */
};

/* ---- Zero-Copy DMA-BUF Swapchain Present IPC (trike-gpud -> trikernel-wl) ---- */
#define TRIKE_DMABUF_OP_CREATE     1U
#define TRIKE_DMABUF_OP_PRESENT    2U
#define TRIKE_DMABUF_OP_DESTROY    3U
#define TRIKE_DMABUF_MAX_IMGS      8U

struct trike_dmabuf_msg {
	uint32_t op;
	uint32_t width;
	uint32_t height;
	uint32_t drm_fourcc;
	uint32_t image_count;
	uint32_t img_idx;
	int32_t  rel_x;
	int32_t  rel_y;
	uint64_t hwnd_id;
	uint64_t sc_id;
	uint64_t modifier;
	uint32_t strides[TRIKE_DMABUF_MAX_IMGS];
	uint32_t offsets[TRIKE_DMABUF_MAX_IMGS];
};

#endif /* FKI_SEAMLESS_H */
