/*
 * Trike NVRM forwarding protocol.
 *
 * macOS runs NullMoth's NVK unchanged. NVK talks to an IOKit service named
 * "NVRM" with NVIDIA's RM escapes; Trike's NVRM kext forwards each escape over
 * /dev/xnu-hostcall to trike-nvrmd, which replays it on /dev/nvidiactl and
 * /dev/nvidia0 and hands back host physical pages for CPU mappings.
 *
 * The kext rewrites everything process-local before forwarding: fd numbers
 * become connection ids and embedded parameter pointers become inline bytes.
 * trike-nvrmd turns connection ids into its own Linux fds.
 */
#ifndef TNV_PROTO_H
#define TNV_PROTO_H

#include <stdint.h>

#define TNV_MAGIC      0x564e5254u  /* "TRNV" */
#define TNV_MAX_CONN   4096         /* connection ids are 1..TNV_MAX_CONN-1 */
#define TNV_MAX_STRUCT 4096         /* escape structs are small */
#define TNV_MAX_BLOB   (1u << 20)   /* embedded alloc/control params */
#define TNV_MAX_RANGES 131072       /* physical runs in one CPU mapping */
#define TNV_EVENT_BYTES (TNV_MAX_CONN * 4)

enum tnv_op {
	TNV_HELLO = 1,  /* reset the daemon for a new kext session; reply: event page ranges */
	TNV_OPEN  = 2,  /* arg = 0 control node, 1 GPU node */
	TNV_CLOSE = 3,
	TNV_ESC   = 4,  /* arg = escape number; struct then blob follow */
	TNV_MAP   = 5,  /* reply: the conn's latest RM_MAP_MEMORY as physical ranges */
};

enum tnv_cache { TNV_CACHE_WB = 0, TNV_CACHE_UC = 1 };

struct tnv_req {
	uint32_t magic, op;
	uint32_t conn, arg;
	uint32_t size, blob;
	uint64_t gen;
};

struct tnv_rep {
	int32_t  err;            /* 0, or -errno when the escape never reached RM */
	uint32_t size, blob;     /* TNV_ESC: struct and blob follow */
	uint32_t nranges, cache; /* TNV_MAP, TNV_HELLO: struct tnv_range[nranges] follow */
	uint32_t pad;
};

struct tnv_range { uint64_t pa, len; };

/* RM escapes (nv_escape.h, nv-ioctl-numbers.h) */
#define TNV_ESC_RM_ALLOC_MEMORY 0x27
#define TNV_ESC_RM_FREE         0x29
#define TNV_ESC_RM_CONTROL      0x2A
#define TNV_ESC_RM_ALLOC        0x2B
#define TNV_ESC_RM_MAP_MEMORY   0x4E
#define TNV_ESC_RM_UNMAP_MEMORY 0x4F
#define TNV_ESC_CARD_INFO       200
#define TNV_ESC_REGISTER_FD     201
#define TNV_ESC_ALLOC_OS_EVENT  206
#define TNV_ESC_FREE_OS_EVENT   207

#define TNV_NV_OK               0x00
#define TNV_NV_ERR_NOT_SUPPORTED 0x56

#define TNV_CLASS_OS_EVENT      0x0079  /* NV01_EVENT_OS_EVENT: params.data is an fd */
#define TNV_CLASS_OS_DESCRIPTOR 0x0071  /* NV01_MEMORY_SYSTEM_OS_DESCRIPTOR */

/* Byte offsets in the escape structs (identical in the 610 and 620 headers) */
#define TNV_OS21_SIZE        32  /* NVOS21_PARAMETERS */
#define TNV_OS21_HCLASS      12
#define TNV_OS21_PALLOCPARMS 16
#define TNV_OS54_SIZE        32  /* NVOS54_PARAMETERS */
#define TNV_OS54_PARAMS      16
#define TNV_OS54_PARAMSSIZE  24
#define TNV_OS02FD_SIZE      56  /* nv_ioctl_nvos02_parameters_with_fd */
#define TNV_OS02_HCLASS      12
#define TNV_OS02_STATUS      40
#define TNV_OS02FD_FD        48
#define TNV_OS33FD_SIZE      56  /* nv_ioctl_nvos33_parameters_with_fd */
#define TNV_OS33_HMEMORY      8
#define TNV_OS33_LENGTH      24
#define TNV_OS33_PLINEAR     32
#define TNV_OS33_STATUS      40
#define TNV_OS33FD_FD        48
#define TNV_OS34_SIZE        32  /* NVOS34_PARAMETERS */
#define TNV_OS34_HMEMORY      8
#define TNV_OS34_PLINEAR     16
#define TNV_OS34_STATUS      24
#define TNV_REGFD_SIZE        4  /* nv_ioctl_register_fd_t */
#define TNV_OSEVT_SIZE       16  /* nv_ioctl_alloc_os_event_t, nv_ioctl_free_os_event_t */
#define TNV_OSEVT_FD          8
#define TNV_OSEVT_STATUS     12
#define TNV_0005_DATA        16  /* NV0005_ALLOC_PARAMETERS.data */

#endif
