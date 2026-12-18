// SPDX-License-Identifier: MIT
/*
 * trike-nvrmd: runs Trike macOS's RM escapes on the host's NVIDIA driver.
 *
 * TrikeNVRM.kext forwards every escape NVK makes over /dev/xnu-hostcall
 * (tnv_proto.h). Each macOS connection gets its own /dev/nvidiactl or
 * /dev/nvidia0 fd here, escapes are replayed with ioctl, and an RM CPU mapping
 * is mmapped in this process and returned as host physical ranges for macOS
 * to map. RM events on an fd bump a counter in a page macOS maps.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "tnv_proto.h"

#define HC_MAX ((8UL << 20) + 4096)
struct xnu_hostcall_xlate { uint64_t va, len, out, max; };
struct xnu_hostcall_range { uint64_t va, len; };
#define XNU_HOSTCALL_XLATE _IOWR('X', 1, struct xnu_hostcall_xlate)
#define XNU_HOSTCALL_PIN   _IOW('X', 2, struct xnu_hostcall_range)
#define NV_IOCTL_MAGIC     'F'
#define PAGE               4096UL
#define GRAVE_SECONDS      5.0   /* macOS may still map a closed connection's memory briefly */

struct map {
	struct map *next;
	uint32_t hmem;
	uint64_t cookie;           /* RM's pLinearAddress for the mapping */
	void *va;
	size_t len;
	struct tnv_range *rg;
	uint32_t nrg, cache;
};

struct conn {
	int fd;                    /* -1: free */
	int type;
	int evt;                   /* RM events are delivered to this fd */
	struct map *maps;
	struct map *last;          /* what TNV_MAP returns */
};

struct grave { struct grave *next; int fd; struct map *maps; double deadline; };

static struct conn conns[TNV_MAX_CONN];
static struct grave *graves;
static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static int hcfd, wakefd[2];
static uint64_t gen;
static volatile uint32_t *evpage;
static struct tnv_range evrg[TNV_EVENT_BYTES / PAGE];
static uint32_t nevrg;
static const char *gpu_node = "/dev/nvidia0";
static int verbose;

#define LOG(...) do { fprintf(stderr, "trike-nvrmd: " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define VLOG(...) do { if (verbose) LOG(__VA_ARGS__); } while (0)

static inline uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void wake_events(void) { char c = 1; (void)!write(wakefd[1], &c, 1); }

static int conn_fd(uint32_t id)
{
	return id && id < TNV_MAX_CONN ? conns[id].fd : -1;
}

/* Host physical runs backing [va, va+len), merged where contiguous. */
static int xlate(void *va, size_t len, struct tnv_range **out, uint32_t *n)
{
	size_t pages = len / PAGE;
	uint64_t *pa = malloc(pages * sizeof(*pa));
	if (!pa)
		return -ENOMEM;
	struct xnu_hostcall_xlate x = { (uintptr_t)va, len, (uintptr_t)pa, pages };
	if (ioctl(hcfd, XNU_HOSTCALL_XLATE, &x) < 0) {
		/* A mapping whose pages are faulted in lazily: touch them and ask again. */
		for (size_t i = 0; i < pages; i++)
			(void)*(volatile char *)((char *)va + i * PAGE);
		if (ioctl(hcfd, XNU_HOSTCALL_XLATE, &x) < 0) {
			int e = -errno;
			free(pa);
			return e;
		}
	}
	struct tnv_range *rg = malloc(pages * sizeof(*rg));
	uint32_t k = 0;
	if (!rg) {
		free(pa);
		return -ENOMEM;
	}
	for (size_t i = 0; i < pages; i++) {
		if (k && rg[k - 1].pa + rg[k - 1].len == pa[i])
			rg[k - 1].len += PAGE;
		else
			rg[k++] = (struct tnv_range){ pa[i], PAGE };
	}
	free(pa);
	*out = rg;
	*n = k;
	return 0;
}

static void map_free(struct map *m)
{
	munmap(m->va, m->len);
	free(m->rg);
	free(m);
}

static void maps_free(struct map *m)
{
	while (m) {
		struct map *n = m->next;
		map_free(m);
		m = n;
	}
}

/* Called with lk held. The fd and its mappings outlive the connection briefly. */
static void conn_close(uint32_t id, int now_too)
{
	struct conn *c = &conns[id];
	if (c->fd < 0)
		return;
	if (now_too) {
		maps_free(c->maps);
		close(c->fd);
	} else {
		struct grave *g = calloc(1, sizeof(*g));
		if (g) {
			*g = (struct grave){ graves, c->fd, c->maps, now() + GRAVE_SECONDS };
			graves = g;
		} else {
			maps_free(c->maps);
			close(c->fd);
		}
	}
	*c = (struct conn){ .fd = -1 };
	wake_events();
}

static void reset_all(void)
{
	for (uint32_t i = 1; i < TNV_MAX_CONN; i++)
		conn_close(i, 1);
	while (graves) {
		struct grave *g = graves;
		graves = g->next;
		maps_free(g->maps);
		close(g->fd);
		free(g);
	}
	memset((void *)evpage, 0, TNV_EVENT_BYTES);
}

/* RM_MAP_MEMORY succeeded with `target` as its fd: map it here and remember the pages. */
static uint32_t map_after(uint32_t target, const uint8_t *st)
{
	struct conn *t = &conns[target];
	uint64_t len = rd64(st + TNV_OS33_LENGTH);
	size_t mlen = (len + PAGE - 1) & ~(PAGE - 1);
	void *va = mmap(NULL, mlen, PROT_READ | PROT_WRITE, MAP_SHARED, t->fd, 0);
	if (va == MAP_FAILED)
		va = mmap(NULL, mlen, PROT_READ, MAP_SHARED, t->fd, 0);
	if (va == MAP_FAILED) {
		LOG("mmap of %llu bytes on connection %u: %s", (unsigned long long)len, target, strerror(errno));
		return 0x59; /* NV_ERR_OPERATING_SYSTEM */
	}
	struct map *m = calloc(1, sizeof(*m));
	int e = m ? xlate(va, mlen, &m->rg, &m->nrg) : -ENOMEM;
	if (e) {
		LOG("physical pages of a %zu-byte mapping: %s", mlen, strerror(-e));
		munmap(va, mlen);
		free(m);
		return 0x59;
	}
	m->hmem = rd32(st + TNV_OS33_HMEMORY);
	m->cookie = rd64(st + TNV_OS33_PLINEAR);
	m->va = va;
	m->len = mlen;
	m->cache = t->type == 0 ? TNV_CACHE_WB : TNV_CACHE_UC;
	m->next = t->maps;
	t->maps = m;
	t->last = m;
	VLOG("map hMemory 0x%08x %zu bytes on connection %u: %u run(s), first 0x%llx", m->hmem, mlen, target,
	     m->nrg, (unsigned long long)m->rg[0].pa);
	return 0;
}

static void unmap_after(const uint8_t *st)
{
	uint32_t hmem = rd32(st + TNV_OS34_HMEMORY);
	uint64_t cookie = rd64(st + TNV_OS34_PLINEAR);
	for (uint32_t i = 1; i < TNV_MAX_CONN; i++) {
		for (struct map **pp = &conns[i].maps; *pp; pp = &(*pp)->next) {
			struct map *m = *pp;
			if (m->hmem == hmem && m->cookie == cookie) {
				*pp = m->next;
				if (conns[i].last == m)
					conns[i].last = NULL;
				map_free(m);
				return;
			}
		}
	}
}

/* Swaps the connection id at `off` for this process's fd; *target gets the id. */
static int fd_field(uint8_t *st, uint32_t off, uint32_t *target)
{
	uint32_t id = rd32(st + off);
	*target = id;
	if (!id) {
		wr32(st + off, (uint32_t)-1);
		return 0;
	}
	int fd = conn_fd(id);
	if (fd < 0)
		return -EBADF;
	wr32(st + off, (uint32_t)fd);
	return 0;
}

static int do_esc(uint32_t id, uint32_t cmd, uint8_t *st, uint32_t size, uint8_t *blob, uint32_t blen)
{
	struct conn *c = &conns[id];
	uint8_t *pbuf = NULL;
	uint32_t target = 0;
	int e = 0;

	if (blen) {
		/* RM reads its own version's parameter size; newer versions only append fields. */
		pbuf = calloc(1, blen + 4096);
		if (!pbuf)
			return -ENOMEM;
		memcpy(pbuf, blob, blen);
	}
	switch (cmd) {
	case TNV_ESC_RM_ALLOC:
		if (size != TNV_OS21_SIZE) { e = -EINVAL; break; }
		if (pbuf && rd32(st + TNV_OS21_HCLASS) == TNV_CLASS_OS_EVENT && blen >= TNV_0005_DATA + 8) {
			int fd = conn_fd((uint32_t)rd64(pbuf + TNV_0005_DATA));
			if (fd < 0) { e = -EBADF; break; }
			wr64(pbuf + TNV_0005_DATA, (uint64_t)fd);
		}
		wr64(st + TNV_OS21_PALLOCPARMS, (uintptr_t)pbuf);
		break;
	case TNV_ESC_RM_CONTROL:
		if (size != TNV_OS54_SIZE) { e = -EINVAL; break; }
		wr64(st + TNV_OS54_PARAMS, (uintptr_t)pbuf);
		break;
	case TNV_ESC_RM_ALLOC_MEMORY:
		if (size != TNV_OS02FD_SIZE) { e = -EINVAL; break; }
		e = fd_field(st, TNV_OS02FD_FD, &target);
		break;
	case TNV_ESC_RM_MAP_MEMORY:
		if (size != TNV_OS33FD_SIZE) { e = -EINVAL; break; }
		e = fd_field(st, TNV_OS33FD_FD, &target);
		if (!e && !target)
			e = -EBADF;
		break;
	case TNV_ESC_REGISTER_FD:
		if (size != TNV_REGFD_SIZE) { e = -EINVAL; break; }
		e = fd_field(st, 0, &target);
		break;
	case TNV_ESC_ALLOC_OS_EVENT:
	case TNV_ESC_FREE_OS_EVENT:
		if (size != TNV_OSEVT_SIZE) { e = -EINVAL; break; }
		e = fd_field(st, TNV_OSEVT_FD, &target);
		break;
	default:
		break;
	}

	if (!e && ioctl(c->fd, _IOC(_IOC_READ | _IOC_WRITE, NV_IOCTL_MAGIC, cmd, size), st) < 0)
		e = -errno;

	if (!e) {
		switch (cmd) {
		case TNV_ESC_RM_MAP_MEMORY:
			if (rd32(st + TNV_OS33_STATUS) == TNV_NV_OK) {
				uint32_t s = map_after(target, st);
				if (s)
					wr32(st + TNV_OS33_STATUS, s);
			}
			break;
		case TNV_ESC_RM_UNMAP_MEMORY:
			if (size == TNV_OS34_SIZE)
				unmap_after(st);
			break;
		case TNV_ESC_ALLOC_OS_EVENT:
		case TNV_ESC_FREE_OS_EVENT:
			if (target && rd32(st + TNV_OSEVT_STATUS) == TNV_NV_OK) {
				conns[target].evt = cmd == TNV_ESC_ALLOC_OS_EVENT;
				wake_events();
			}
			break;
		}
		if (pbuf)
			memcpy(blob, pbuf, blen);
	}
	VLOG("conn %u esc 0x%02x (%u+%u bytes) -> %d", id, cmd, size, blen, e);
	free(pbuf);
	return e;
}

/* Handles one request; returns the reply length in `out`. */
static size_t handle(const uint8_t *in, size_t n, uint8_t *out)
{
	const struct tnv_req *q = (const void *)in;
	struct tnv_rep *r = (void *)out;
	uint8_t *data = out + sizeof(*r);
	*r = (struct tnv_rep){ 0 };

	if (n < sizeof(*q) || q->magic != TNV_MAGIC) {
		r->err = -EPROTO;
		return sizeof(*r);
	}
	if (q->op == TNV_HELLO) {
		reset_all();
		gen = q->gen;
		memcpy(data, evrg, nevrg * sizeof(*evrg));
		r->nranges = nevrg;
		LOG("macOS connected (session %llx)", (unsigned long long)gen);
		return sizeof(*r) + nevrg * sizeof(*evrg);
	}
	if (q->gen != gen) {
		r->err = -ESTALE;
		return sizeof(*r);
	}
	if (!q->conn || q->conn >= TNV_MAX_CONN) {
		r->err = -EBADF;
		return sizeof(*r);
	}
	struct conn *c = &conns[q->conn];

	switch (q->op) {
	case TNV_OPEN: {
		if (c->fd >= 0)
			conn_close(q->conn, 0);
		int fd = open(q->arg ? gpu_node : "/dev/nvidiactl", O_RDWR | O_CLOEXEC);
		if (fd < 0) {
			r->err = -errno;
			LOG("open %s: %s", q->arg ? gpu_node : "/dev/nvidiactl", strerror(errno));
			break;
		}
		*c = (struct conn){ .fd = fd, .type = q->arg ? 1 : 0 };
		__atomic_store_n(&evpage[q->conn], 0, __ATOMIC_RELEASE);
		break;
	}
	case TNV_CLOSE:
		conn_close(q->conn, 0);
		break;
	case TNV_ESC: {
		if (c->fd < 0) { r->err = -EBADF; break; }
		if (q->size > TNV_MAX_STRUCT || q->blob > TNV_MAX_BLOB || n < sizeof(*q) + q->size + q->blob) {
			r->err = -EINVAL;
			break;
		}
		memcpy(data, in + sizeof(*q), q->size + q->blob);
		r->err = do_esc(q->conn, q->arg, data, q->size, data + q->size, q->blob);
		if (r->err)
			break;
		r->size = q->size;
		r->blob = q->blob;
		return sizeof(*r) + q->size + q->blob;
	}
	case TNV_MAP: {
		struct map *m = c->fd >= 0 ? c->last : NULL;
		if (!m) { r->err = -ENOENT; break; }
		if (m->nrg > TNV_MAX_RANGES) { r->err = -E2BIG; break; }
		memcpy(data, m->rg, m->nrg * sizeof(*m->rg));
		r->nranges = m->nrg;
		r->cache = m->cache;
		return sizeof(*r) + m->nrg * sizeof(*m->rg);
	}
	default:
		r->err = -EOPNOTSUPP;
	}
	return sizeof(*r);
}

/* Bumps a connection's counter whenever RM signals its fd, and retires closed connections. */
static void *event_thread(void *arg)
{
	struct pollfd pf[TNV_MAX_CONN + 1];
	uint32_t ids[TNV_MAX_CONN + 1];
	(void)arg;
	for (;;) {
		int n = 1;
		pthread_mutex_lock(&lk);
		double t = now();
		for (struct grave **gp = &graves; *gp;) {
			struct grave *g = *gp;
			if (g->deadline <= t) {
				*gp = g->next;
				maps_free(g->maps);
				close(g->fd);
				free(g);
			} else {
				gp = &g->next;
			}
		}
		pf[0] = (struct pollfd){ .fd = wakefd[0], .events = POLLIN };
		for (uint32_t i = 1; i < TNV_MAX_CONN; i++)
			if (conns[i].fd >= 0 && conns[i].evt) {
				pf[n] = (struct pollfd){ .fd = conns[i].fd, .events = POLLIN | POLLPRI };
				ids[n++] = i;
			}
		pthread_mutex_unlock(&lk);

		if (poll(pf, n, graves ? 1000 : -1) <= 0)
			continue;
		if (pf[0].revents) {
			char buf[64];
			(void)!read(wakefd[0], buf, sizeof(buf));
		}
		for (int i = 1; i < n; i++)
			if (pf[i].revents & (POLLIN | POLLPRI))
				__atomic_add_fetch(&evpage[ids[i]], 1, __ATOMIC_RELEASE);
	}
	return NULL;
}

static void on_term(int sig)
{
	(void)sig;
	_exit(0);
}

int main(int argc, char **argv)
{
	const char *hc = "/dev/xnu-hostcall";
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--hostcall") && i + 1 < argc)
			hc = argv[++i];
		else if (!strcmp(argv[i], "--gpu") && i + 1 < argc)
			gpu_node = argv[++i];
		else if (!strcmp(argv[i], "-v"))
			verbose = 1;
		else {
			fprintf(stderr, "usage: %s [--hostcall DEV] [--gpu /dev/nvidiaN] [-v]\n", argv[0]);
			return 2;
		}
	}
	signal(SIGTERM, on_term);
	signal(SIGINT, on_term);

	struct rlimit rl;
	if (!getrlimit(RLIMIT_NOFILE, &rl)) {
		rl.rlim_cur = rl.rlim_max;
		setrlimit(RLIMIT_NOFILE, &rl);
	}
	for (uint32_t i = 0; i < TNV_MAX_CONN; i++)
		conns[i] = (struct conn){ .fd = -1 };

	hcfd = open(hc, O_RDWR | O_CLOEXEC);
	if (hcfd < 0) {
		LOG("open %s: %s", hc, strerror(errno));
		return 1;
	}
	evpage = mmap(NULL, TNV_EVENT_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
	if (evpage == MAP_FAILED) {
		LOG("event page: %s", strerror(errno));
		return 1;
	}
	memset((void *)evpage, 0, TNV_EVENT_BYTES);
	struct xnu_hostcall_range pin = { (uintptr_t)evpage, TNV_EVENT_BYTES };
	struct tnv_range *rg;
	if (ioctl(hcfd, XNU_HOSTCALL_PIN, &pin) < 0 || xlate((void *)evpage, TNV_EVENT_BYTES, &rg, &nevrg)) {
		LOG("pinning the event page: %s", strerror(errno));
		return 1;
	}
	memcpy(evrg, rg, nevrg * sizeof(*rg));
	free(rg);

	if (pipe2(wakefd, O_CLOEXEC | O_NONBLOCK)) {
		LOG("pipe: %s", strerror(errno));
		return 1;
	}
	pthread_t th;
	pthread_create(&th, NULL, event_thread, NULL);

	uint8_t *in = malloc(8 + HC_MAX), *out = malloc(8 + HC_MAX);
	if (!in || !out)
		return 1;
	LOG("serving %s for %s", hc, gpu_node);
	for (;;) {
		ssize_t n = read(hcfd, in, 8 + HC_MAX);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			LOG("read %s: %s", hc, strerror(errno));
			return 1;
		}
		if (n < 8)
			continue;
		memcpy(out, in, 8);
		pthread_mutex_lock(&lk);
		size_t len = handle(in + 8, (size_t)n - 8, out + 8);
		pthread_mutex_unlock(&lk);
		if (write(hcfd, out, 8 + len) < 0 && errno != EINVAL)
			LOG("write %s: %s", hc, strerror(errno));
	}
}
