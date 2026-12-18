#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client-core.h>

#define MAX_OVERLAY_ENTRIES 32

#define ZWLR_LAYER_SHELL_V1_GET_LAYER_SURFACE 0u

#define ZWLR_LAYER_SURFACE_V1_SET_SIZE 0u
#define ZWLR_LAYER_SURFACE_V1_SET_ANCHOR 1u
#define ZWLR_LAYER_SURFACE_V1_SET_EXCLUSIVE_ZONE 2u
#define ZWLR_LAYER_SURFACE_V1_SET_MARGIN 3u
#define ZWLR_LAYER_SURFACE_V1_SET_KEYBOARD_INTERACTIVITY 4u
#define ZWLR_LAYER_SURFACE_V1_DESTROY 7u
#define ZWLR_LAYER_SURFACE_V1_SET_LAYER 8u

#define WL_SURFACE_DESTROY 0u
#define WL_SURFACE_ATTACH 1u
#define WL_SURFACE_COMMIT 6u

typedef void *(*dlsym_fn)(void *, const char *);
typedef struct wl_proxy *(*marshal_array_ctor_ver_fn)(
    struct wl_proxy *, uint32_t, union wl_argument *,
    const struct wl_interface *, uint32_t);
typedef struct wl_proxy *(*marshal_array_ctor_fn)(
    struct wl_proxy *, uint32_t, union wl_argument *,
    const struct wl_interface *);
typedef struct wl_proxy *(*marshal_array_flags_fn)(
    struct wl_proxy *, uint32_t, const struct wl_interface *,
    uint32_t, uint32_t, union wl_argument *);
typedef void (*marshal_array_fn)(
    struct wl_proxy *, uint32_t, union wl_argument *);
typedef void (*proxy_destroy_fn)(struct wl_proxy *);
typedef const char *(*proxy_get_class_fn)(struct wl_proxy *);

struct overlay_entry {
    struct wl_proxy *layer_surface;
    struct wl_proxy *wl_surface;
    /* 0 = mapped/normal, 1 = attach(NULL) seen, 2 = unmapped (re-apply on next commit) */
    int unmap_state;
    bool needs_zone;
};

static _Atomic(dlsym_fn) g_real_dlsym = NULL;
static _Atomic(marshal_array_ctor_ver_fn) g_real_ctor_ver = NULL;
static _Atomic(marshal_array_ctor_fn) g_real_ctor = NULL;
static _Atomic(marshal_array_flags_fn) g_real_flags = NULL;
static _Atomic(marshal_array_fn) g_real_marshal_array = NULL;
static _Atomic(proxy_destroy_fn) g_real_proxy_destroy = NULL;
static _Atomic(proxy_destroy_fn) g_real_wrapper_destroy = NULL;
static _Atomic(proxy_get_class_fn) g_real_get_class = NULL;

#ifdef DISCORD_VIDEO_PROBE_WRAPPER
typedef int (*pidfd_spawn_fn)(
    int *__restrict, const char *__restrict,
    const posix_spawn_file_actions_t *__restrict,
    const posix_spawnattr_t *__restrict,
    char *const[__restrict_arr], char *const[__restrict_arr]);
typedef int (*posix_spawn_fn)(
    pid_t *__restrict, const char *__restrict,
    const posix_spawn_file_actions_t *__restrict,
    const posix_spawnattr_t *__restrict,
    char *const[__restrict_arr], char *const[__restrict_arr]);
typedef int (*execvp_fn)(const char *, char *const[]);

static _Atomic(pidfd_spawn_fn) g_real_pidfd_spawnp = NULL;
static _Atomic(pidfd_spawn_fn) g_real_pidfd_spawn = NULL;
static _Atomic(posix_spawn_fn) g_real_posix_spawnp = NULL;
static _Atomic(posix_spawn_fn) g_real_posix_spawn = NULL;
static _Atomic(execvp_fn) g_real_execvp = NULL;
#endif

static pthread_mutex_t g_mutex = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static struct overlay_entry g_entries[MAX_OVERLAY_ENTRIES];

static dlsym_fn get_real_dlsym(void) {
    dlsym_fn fn = atomic_load_explicit(&g_real_dlsym, memory_order_acquire);
    if (!fn) {
        fn = (dlsym_fn)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
        if (!fn) {
            fn = (dlsym_fn)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
        }
        atomic_store_explicit(&g_real_dlsym, fn, memory_order_release);
    }
    return fn;
}

__attribute__((constructor))
static void init_real_dlsym(void) {
    dlsym_fn real_dlsym = get_real_dlsym();
#ifdef DISCORD_VIDEO_PROBE_WRAPPER
    if (real_dlsym) {
        atomic_store_explicit(&g_real_pidfd_spawnp, (pidfd_spawn_fn)real_dlsym(RTLD_NEXT, "pidfd_spawnp"), memory_order_release);
        atomic_store_explicit(&g_real_pidfd_spawn, (pidfd_spawn_fn)real_dlsym(RTLD_NEXT, "pidfd_spawn"), memory_order_release);
        atomic_store_explicit(&g_real_posix_spawnp, (posix_spawn_fn)real_dlsym(RTLD_NEXT, "posix_spawnp"), memory_order_release);
        atomic_store_explicit(&g_real_posix_spawn, (posix_spawn_fn)real_dlsym(RTLD_NEXT, "posix_spawn"), memory_order_release);
        atomic_store_explicit(&g_real_execvp, (execvp_fn)real_dlsym(RTLD_NEXT, "execvp"), memory_order_release);
    }
#else
    (void)real_dlsym;
#endif
}

static bool proxy_has_class(struct wl_proxy *proxy, const char *expected) {
    if (!proxy) {
        return false;
    }
    proxy_get_class_fn get_cls = atomic_load_explicit(&g_real_get_class, memory_order_acquire);
    if (!get_cls) {
        return true;
    }
    const char *cls = get_cls(proxy);
    return cls && strcmp(cls, expected) == 0;
}

static void send_exclusive_zone_minus_one_locked(struct wl_proxy *layer_surface, const char *reason) {
    if (!proxy_has_class(layer_surface, "zwlr_layer_surface_v1")) {
        return;
    }

    union wl_argument zone_args[1];
    zone_args[0].i = -1;

    marshal_array_fn send = atomic_load_explicit(&g_real_marshal_array, memory_order_acquire);
    if (send) {
        send(layer_surface, ZWLR_LAYER_SURFACE_V1_SET_EXCLUSIVE_ZONE, zone_args);
        fprintf(stderr, "[discord-overlay-fix] set_exclusive_zone(-1) (%s)\n", reason);
        return;
    }

    marshal_array_flags_fn send_flags = atomic_load_explicit(&g_real_flags, memory_order_acquire);
    if (send_flags) {
        send_flags(layer_surface, ZWLR_LAYER_SURFACE_V1_SET_EXCLUSIVE_ZONE, NULL, 0, 0, zone_args);
        fprintf(stderr, "[discord-overlay-fix] set_exclusive_zone(-1) (%s, flags)\n", reason);
    }
}

static void untrack_proxy_locked(struct wl_proxy *proxy) {
    if (!proxy) {
        return;
    }
    for (int i = 0; i < MAX_OVERLAY_ENTRIES; i++) {
        if (g_entries[i].layer_surface == proxy || g_entries[i].wl_surface == proxy) {
            g_entries[i].layer_surface = NULL;
            g_entries[i].wl_surface = NULL;
            g_entries[i].unmap_state = 0;
            g_entries[i].needs_zone = false;
        }
    }
}

static void track_overlay_locked(struct wl_proxy *layer_surface, struct wl_proxy *wl_surface) {
    int free_slot = -1;
    for (int i = 0; i < MAX_OVERLAY_ENTRIES; i++) {
        if (g_entries[i].layer_surface == layer_surface ||
            (wl_surface && g_entries[i].wl_surface == wl_surface)) {
            g_entries[i].layer_surface = layer_surface;
            g_entries[i].wl_surface = wl_surface;
            g_entries[i].unmap_state = 0;
            g_entries[i].needs_zone = false;
            return;
        }
        if (free_slot < 0 && g_entries[i].layer_surface == NULL) {
            free_slot = i;
        }
    }
    int slot = (free_slot >= 0) ? free_slot : 0;
    g_entries[slot].layer_surface = layer_surface;
    g_entries[slot].wl_surface = wl_surface;
    g_entries[slot].unmap_state = 0;
    g_entries[slot].needs_zone = false;
}

static struct overlay_entry *find_by_layer_surface_locked(struct wl_proxy *proxy) {
    if (!proxy) {
        return NULL;
    }
    for (int i = 0; i < MAX_OVERLAY_ENTRIES; i++) {
        if (g_entries[i].layer_surface == proxy) {
            return &g_entries[i];
        }
    }
    return NULL;
}

static struct overlay_entry *find_by_wl_surface_locked(struct wl_proxy *proxy) {
    if (!proxy) {
        return NULL;
    }
    for (int i = 0; i < MAX_OVERLAY_ENTRIES; i++) {
        if (g_entries[i].wl_surface == proxy && g_entries[i].layer_surface != NULL) {
            return &g_entries[i];
        }
    }
    return NULL;
}

static void maybe_patch_new_layer_surface(
    struct wl_proxy *surface,
    uint32_t opcode,
    const struct wl_interface *interface,
    union wl_argument *args) {
    if (!surface || opcode != ZWLR_LAYER_SHELL_V1_GET_LAYER_SURFACE ||
        !interface || !interface->name ||
        strcmp(interface->name, "zwlr_layer_surface_v1") != 0 ||
        !args || !args[4].s ||
        strcmp(args[4].s, "discord-overlay") != 0) {
        return;
    }

    struct wl_proxy *wl_surf = (struct wl_proxy *)args[1].o;
    pthread_mutex_lock(&g_mutex);
    track_overlay_locked(surface, wl_surf);
    send_exclusive_zone_minus_one_locked(surface, "create");
    pthread_mutex_unlock(&g_mutex);
}

/*
 * Returns true if the request was rewritten into out_patched_zone and the caller
 * should forward out_patched_zone instead of args.
 */
static bool handle_outgoing_request(
    struct wl_proxy *proxy,
    uint32_t opcode,
    uint32_t flags,
    union wl_argument *args,
    union wl_argument *out_patched_zone) {
    pthread_mutex_lock(&g_mutex);

    struct overlay_entry *e = find_by_layer_surface_locked(proxy);
    if (e) {
        if (!proxy_has_class(proxy, "zwlr_layer_surface_v1")) {
            untrack_proxy_locked(proxy);
            pthread_mutex_unlock(&g_mutex);
            return false;
        }
        if ((flags & WL_MARSHAL_FLAG_DESTROY) || opcode == ZWLR_LAYER_SURFACE_V1_DESTROY) {
            untrack_proxy_locked(proxy);
            pthread_mutex_unlock(&g_mutex);
            return false;
        }
        if (opcode == ZWLR_LAYER_SURFACE_V1_SET_EXCLUSIVE_ZONE && args && args[0].i != -1) {
            out_patched_zone[0].i = -1;
            e->needs_zone = false;
            fprintf(stderr, "[discord-overlay-fix] rewrote set_exclusive_zone(%d -> -1)\n", args[0].i);
            pthread_mutex_unlock(&g_mutex);
            return true;
        }
        if (opcode == ZWLR_LAYER_SURFACE_V1_SET_SIZE ||
            opcode == ZWLR_LAYER_SURFACE_V1_SET_ANCHOR ||
            opcode == ZWLR_LAYER_SURFACE_V1_SET_MARGIN ||
            opcode == ZWLR_LAYER_SURFACE_V1_SET_KEYBOARD_INTERACTIVITY ||
            opcode == ZWLR_LAYER_SURFACE_V1_SET_LAYER) {
            e->needs_zone = true;
        }
        pthread_mutex_unlock(&g_mutex);
        return false;
    }

    e = find_by_wl_surface_locked(proxy);
    if (e) {
        if (!proxy_has_class(proxy, "wl_surface")) {
            untrack_proxy_locked(proxy);
            pthread_mutex_unlock(&g_mutex);
            return false;
        }
        if ((flags & WL_MARSHAL_FLAG_DESTROY) || opcode == WL_SURFACE_DESTROY) {
            untrack_proxy_locked(proxy);
            pthread_mutex_unlock(&g_mutex);
            return false;
        }
        if (opcode == WL_SURFACE_ATTACH && args) {
            if (args[0].o == NULL) {
                e->unmap_state = 1;
            } else if (e->unmap_state != 0) {
                e->unmap_state = 0;
                e->needs_zone = true;
            }
        } else if (opcode == WL_SURFACE_COMMIT) {
            struct wl_proxy *ls = e->layer_surface;
            if (e->unmap_state == 1) {
                e->unmap_state = 2;
            } else if (e->unmap_state == 2) {
                e->unmap_state = 0;
                e->needs_zone = false;
                if (ls) {
                    send_exclusive_zone_minus_one_locked(ls, "remap");
                }
            } else if (e->needs_zone) {
                e->needs_zone = false;
                if (ls) {
                    send_exclusive_zone_minus_one_locked(ls, "reconfigure");
                }
            }
        }
    }

    pthread_mutex_unlock(&g_mutex);
    return false;
}

static void hook_proxy_destroy(struct wl_proxy *proxy) {
    pthread_mutex_lock(&g_mutex);
    untrack_proxy_locked(proxy);
    pthread_mutex_unlock(&g_mutex);

    proxy_destroy_fn real = atomic_load_explicit(&g_real_proxy_destroy, memory_order_acquire);
    if (real) {
        real(proxy);
    }
}

static void hook_wrapper_destroy(struct wl_proxy *proxy) {
    pthread_mutex_lock(&g_mutex);
    untrack_proxy_locked(proxy);
    pthread_mutex_unlock(&g_mutex);

    proxy_destroy_fn real = atomic_load_explicit(&g_real_wrapper_destroy, memory_order_acquire);
    if (real) {
        real(proxy);
    }
}

static struct wl_proxy *hook_marshal_array_ctor_ver(
    struct wl_proxy *proxy,
    uint32_t opcode,
    union wl_argument *args,
    const struct wl_interface *interface,
    uint32_t version) {
    marshal_array_ctor_ver_fn real = atomic_load_explicit(&g_real_ctor_ver, memory_order_acquire);
    struct wl_proxy *ret = real(proxy, opcode, args, interface, version);
    maybe_patch_new_layer_surface(ret, opcode, interface, args);
    return ret;
}

static struct wl_proxy *hook_marshal_array_ctor(
    struct wl_proxy *proxy,
    uint32_t opcode,
    union wl_argument *args,
    const struct wl_interface *interface) {
    marshal_array_ctor_fn real = atomic_load_explicit(&g_real_ctor, memory_order_acquire);
    struct wl_proxy *ret = real(proxy, opcode, args, interface);
    maybe_patch_new_layer_surface(ret, opcode, interface, args);
    return ret;
}

static struct wl_proxy *hook_marshal_array_flags(
    struct wl_proxy *proxy,
    uint32_t opcode,
    const struct wl_interface *interface,
    uint32_t version,
    uint32_t flags,
    union wl_argument *args) {
    marshal_array_flags_fn real = atomic_load_explicit(&g_real_flags, memory_order_acquire);
    if (!interface) {
        union wl_argument patched[1];
        if (handle_outgoing_request(proxy, opcode, flags, args, patched)) {
            return real(proxy, opcode, interface, version, flags, patched);
        }
    }
    struct wl_proxy *ret = real(proxy, opcode, interface, version, flags, args);
    maybe_patch_new_layer_surface(ret, opcode, interface, args);
    return ret;
}

static void hook_marshal_array(
    struct wl_proxy *proxy,
    uint32_t opcode,
    union wl_argument *args) {
    marshal_array_fn real = atomic_load_explicit(&g_real_marshal_array, memory_order_acquire);
    union wl_argument patched[1];
    if (handle_outgoing_request(proxy, opcode, 0, args, patched)) {
        real(proxy, opcode, patched);
        return;
    }
    real(proxy, opcode, args);
}

static void cache_helpers(void *handle) {
    dlsym_fn real_dlsym = get_real_dlsym();
    if (!atomic_load_explicit(&g_real_marshal_array, memory_order_acquire)) {
        void *fn = real_dlsym(handle, "wl_proxy_marshal_array");
        if (fn) {
            atomic_store_explicit(&g_real_marshal_array, (marshal_array_fn)fn, memory_order_release);
        }
    }
    if (!atomic_load_explicit(&g_real_get_class, memory_order_acquire)) {
        void *fn = real_dlsym(handle, "wl_proxy_get_class");
        if (fn) {
            atomic_store_explicit(&g_real_get_class, (proxy_get_class_fn)fn, memory_order_release);
        }
    }
}

void *dlsym(void *handle, const char *symbol) {
    dlsym_fn real_dlsym = get_real_dlsym();
    void *sym = real_dlsym(handle, symbol);
    if (!sym) {
        return sym;
    }

    if (strcmp(symbol, "wl_proxy_marshal_array_constructor_versioned") == 0) {
        atomic_store_explicit(&g_real_ctor_ver, (marshal_array_ctor_ver_fn)sym, memory_order_release);
        cache_helpers(handle);
        return (void *)hook_marshal_array_ctor_ver;
    }
    if (strcmp(symbol, "wl_proxy_marshal_array_constructor") == 0) {
        atomic_store_explicit(&g_real_ctor, (marshal_array_ctor_fn)sym, memory_order_release);
        cache_helpers(handle);
        return (void *)hook_marshal_array_ctor;
    }
    if (strcmp(symbol, "wl_proxy_marshal_array_flags") == 0) {
        atomic_store_explicit(&g_real_flags, (marshal_array_flags_fn)sym, memory_order_release);
        cache_helpers(handle);
        return (void *)hook_marshal_array_flags;
    }
    if (strcmp(symbol, "wl_proxy_marshal_array") == 0) {
        atomic_store_explicit(&g_real_marshal_array, (marshal_array_fn)sym, memory_order_release);
        cache_helpers(handle);
        return (void *)hook_marshal_array;
    }
    if (strcmp(symbol, "wl_proxy_destroy") == 0) {
        atomic_store_explicit(&g_real_proxy_destroy, (proxy_destroy_fn)sym, memory_order_release);
        return (void *)hook_proxy_destroy;
    }
    if (strcmp(symbol, "wl_proxy_wrapper_destroy") == 0) {
        atomic_store_explicit(&g_real_wrapper_destroy, (proxy_destroy_fn)sym, memory_order_release);
        return (void *)hook_wrapper_destroy;
    }

    return sym;
}

#ifdef DISCORD_VIDEO_PROBE_WRAPPER
static bool is_video_codec_probe(const char *path) {
    if (!path) {
        return false;
    }
    static const char suffix[] = "/video-codec-probe";
    size_t plen = strlen(path);
    size_t slen = sizeof(suffix) - 1;
    if (plen == slen - 1 && strcmp(path, suffix + 1) == 0) {
        return true;
    }
    return plen >= slen && strcmp(path + plen - slen, suffix) == 0;
}

static bool build_wrapped_probe_argv(
    const char *real_path,
    char *const argv[],
    char **out_argv,
    size_t out_cap) {
    if (!argv || out_cap < 3) {
        return false;
    }
    size_t n = 0;
    while (argv[n] != NULL) {
        n++;
        if (n + 2 >= out_cap) {
            return false;
        }
    }
    out_argv[0] = (char *)DISCORD_VIDEO_PROBE_WRAPPER;
    out_argv[1] = (char *)real_path;
    for (size_t i = 1; i < n; i++) {
        out_argv[i + 1] = argv[i];
    }
    out_argv[n > 0 ? n + 1 : 2] = NULL;
    return true;
}

int pidfd_spawnp(
    int *__restrict pidfd,
    const char *__restrict file,
    const posix_spawn_file_actions_t *__restrict facts,
    const posix_spawnattr_t *__restrict attrp,
    char *const argv[__restrict_arr],
    char *const envp[__restrict_arr]) {
    pidfd_spawn_fn real = atomic_load_explicit(&g_real_pidfd_spawnp, memory_order_acquire);
    if (!real) {
        real = (pidfd_spawn_fn)get_real_dlsym()(RTLD_NEXT, "pidfd_spawnp");
        atomic_store_explicit(&g_real_pidfd_spawnp, real, memory_order_release);
    }
    if (!real) {
        return ENOSYS;
    }
    char *wrapped[64];
    if (is_video_codec_probe(file) && build_wrapped_probe_argv(file, argv, wrapped, 64)) {
        return real(pidfd, DISCORD_VIDEO_PROBE_WRAPPER, facts, attrp, wrapped, envp);
    }
    return real(pidfd, file, facts, attrp, argv, envp);
}

int pidfd_spawn(
    int *__restrict pidfd,
    const char *__restrict path,
    const posix_spawn_file_actions_t *__restrict facts,
    const posix_spawnattr_t *__restrict attrp,
    char *const argv[__restrict_arr],
    char *const envp[__restrict_arr]) {
    pidfd_spawn_fn real = atomic_load_explicit(&g_real_pidfd_spawn, memory_order_acquire);
    if (!real) {
        real = (pidfd_spawn_fn)get_real_dlsym()(RTLD_NEXT, "pidfd_spawn");
        atomic_store_explicit(&g_real_pidfd_spawn, real, memory_order_release);
    }
    if (!real) {
        return ENOSYS;
    }
    char *wrapped[64];
    if (is_video_codec_probe(path) && build_wrapped_probe_argv(path, argv, wrapped, 64)) {
        return real(pidfd, DISCORD_VIDEO_PROBE_WRAPPER, facts, attrp, wrapped, envp);
    }
    return real(pidfd, path, facts, attrp, argv, envp);
}

int posix_spawnp(
    pid_t *__restrict pid,
    const char *__restrict file,
    const posix_spawn_file_actions_t *__restrict facts,
    const posix_spawnattr_t *__restrict attrp,
    char *const argv[__restrict_arr],
    char *const envp[__restrict_arr]) {
    posix_spawn_fn real = atomic_load_explicit(&g_real_posix_spawnp, memory_order_acquire);
    if (!real) {
        real = (posix_spawn_fn)get_real_dlsym()(RTLD_NEXT, "posix_spawnp");
        atomic_store_explicit(&g_real_posix_spawnp, real, memory_order_release);
    }
    if (!real) {
        return ENOSYS;
    }
    char *wrapped[64];
    if (is_video_codec_probe(file) && build_wrapped_probe_argv(file, argv, wrapped, 64)) {
        return real(pid, DISCORD_VIDEO_PROBE_WRAPPER, facts, attrp, wrapped, envp);
    }
    return real(pid, file, facts, attrp, argv, envp);
}

int posix_spawn(
    pid_t *__restrict pid,
    const char *__restrict path,
    const posix_spawn_file_actions_t *__restrict facts,
    const posix_spawnattr_t *__restrict attrp,
    char *const argv[__restrict_arr],
    char *const envp[__restrict_arr]) {
    posix_spawn_fn real = atomic_load_explicit(&g_real_posix_spawn, memory_order_acquire);
    if (!real) {
        real = (posix_spawn_fn)get_real_dlsym()(RTLD_NEXT, "posix_spawn");
        atomic_store_explicit(&g_real_posix_spawn, real, memory_order_release);
    }
    if (!real) {
        return ENOSYS;
    }
    char *wrapped[64];
    if (is_video_codec_probe(path) && build_wrapped_probe_argv(path, argv, wrapped, 64)) {
        return real(pid, DISCORD_VIDEO_PROBE_WRAPPER, facts, attrp, wrapped, envp);
    }
    return real(pid, path, facts, attrp, argv, envp);
}

int execvp(const char *file, char *const argv[]) {
    execvp_fn real = atomic_load_explicit(&g_real_execvp, memory_order_acquire);
    if (!real) {
        real = (execvp_fn)get_real_dlsym()(RTLD_NEXT, "execvp");
        atomic_store_explicit(&g_real_execvp, real, memory_order_release);
    }
    if (!real) {
        errno = ENOSYS;
        return -1;
    }
    char *wrapped[64];
    if (is_video_codec_probe(file) && build_wrapped_probe_argv(file, argv, wrapped, 64)) {
        return real(DISCORD_VIDEO_PROBE_WRAPPER, wrapped);
    }
    return real(file, argv);
}
#endif
