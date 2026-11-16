// SPDX-License-Identifier: GPL-3.0-or-later
/* Simplified LAN sync: discovery, pairing code, manifest compare and a
 * newest-wins copy of saves, favourites and a small settings subset.
 *
 * Wire format is line based and only used by Taiji builds; it is not the
 * original app's protocol.  All sockets live in one worker thread; the UI
 * reads a mutex-protected snapshot. */
#define _GNU_SOURCE
#include "museum_sync.h"

#include "app.h"
#include "config.h"
#include "i18n.h"
#include "library.h"
#include "theme.h"
#include "util.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#ifdef SO_NOSIGPIPE
static void set_nosigpipe(int fd)
{
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
}
#else
static void set_nosigpipe(int fd) { (void)fd; }
#endif

#define SYNC_UDP_PORT 42871
#define SYNC_MAX_PEERS 6
#define SYNC_MAX_UNIT 8 * 1024 * 1024
#define SYNC_IO_TIMEOUT 2000

typedef struct {
    char kind[12];   /* SAVE / FAVORITES / SETTINGS */
    char name[256];
    long size;
    long mtime;
    unsigned long long hash;
    char *data;      /* loaded lazily for sending */
} SyncUnit;

typedef struct {
    SyncUnit *v;
    int n, cap;
} SyncList;

typedef struct {
    char name[64];
    char addr[64];
    int port;
    long seen;
} SyncPeer;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static pthread_t g_thread;
static bool g_thread_live;
static volatile bool g_abort;

enum { CMD_NONE = 0, CMD_CONNECT = 1, CMD_CONFIRM = 2, CMD_BEGIN = 3 };
static int g_cmd;

static MuseumSyncSnapshot g_snap;
static struct App *g_app;

static char g_self_name[64];
static char g_self_nonce[20];
static char g_peer_nonce[20];
static char g_peer_name[64];
static char g_peer_addr[64];
static int g_peer_port;

static SyncPeer g_peers[SYNC_MAX_PEERS];
static int g_peer_count;

static char *g_fav_text;
static char *g_set_text;
static long g_fav_mtime;
static long g_set_mtime;

static bool g_pending_fav;
static bool g_pending_set;

static int g_udp = -1;
static int g_listen = -1;
static int g_listen_port;
static int g_conn = -1;

/* ── small helpers ─────────────────────────────────────────────────────── */

static long now_sec(void) { return (long)time(NULL); }

static unsigned long long sync_hash(const void *data, size_t n)
{
    const unsigned char *p = data;
    unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void make_nonce(char *out, size_t n)
{
    unsigned char buf[8];
    FILE *f = fopen("/dev/urandom", "rb");
    if (f && fread(buf, 1, sizeof(buf), f) == sizeof(buf)) {
        fclose(f);
    } else {
        if (f) fclose(f);
        unsigned long long seed = (unsigned long long)time(NULL) ^
                                  ((unsigned long long)getpid() << 17);
        memcpy(buf, &seed, sizeof(seed));
    }
    for (size_t i = 0; i < sizeof(buf); ++i)
        snprintf(out + i * 2, n - i * 2, "%02x", buf[i]);
}

static void set_status(const char *fmt, ...)
{
    pthread_mutex_lock(&g_mu);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_snap.status, sizeof(g_snap.status), fmt, ap);
    va_end(ap);
    pthread_mutex_unlock(&g_mu);
}

static void set_phase(MuseumSyncPhase phase)
{
    pthread_mutex_lock(&g_mu);
    g_snap.phase = phase;
    pthread_mutex_unlock(&g_mu);
}

static int wait_phase_cmd(MuseumSyncPhase phase, int want, int timeout_ms)
{
    pthread_mutex_lock(&g_mu);
    while (!g_abort && g_snap.phase == phase) {
        if (g_cmd == want) {
            g_cmd = CMD_NONE;
            pthread_mutex_unlock(&g_mu);
            return 1;
        }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 1;
        pthread_cond_timedwait(&g_cv, &g_mu, &ts);
        timeout_ms -= 1000;
        if (timeout_ms <= 0) break;
    }
    pthread_mutex_unlock(&g_mu);
    return 0;
}

static void unit_free(SyncUnit *u)
{
    free(u->data);
    u->data = NULL;
}

static void list_free(SyncList *l)
{
    for (int i = 0; i < l->n; ++i) unit_free(&l->v[i]);
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

static SyncUnit *list_add(SyncList *l)
{
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        SyncUnit *v = realloc(l->v, (size_t)cap * sizeof(*v));
        if (!v) return NULL;
        l->v = v;
        l->cap = cap;
    }
    SyncUnit *u = &l->v[l->n++];
    memset(u, 0, sizeof(*u));
    return u;
}

static SyncUnit *list_find(SyncList *l, const char *kind, const char *name)
{
    for (int i = 0; i < l->n; ++i)
        if (strcmp(l->v[i].kind, kind) == 0 && strcmp(l->v[i].name, name) == 0)
            return &l->v[i];
    return NULL;
}

static char *sync_read_file(const char *path, long *size_out, long *mtime_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0 || n > SYNC_MAX_UNIT) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[n] = 0;
    fclose(f);
    struct stat st;
    if (mtime_out) *mtime_out = stat(path, &st) == 0 ? (long)st.st_mtime : now_sec();
    if (size_out) *size_out = n;
    return buf;
}

static bool write_atomic(const char *path, const void *data, size_t n)
{
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = n == 0 || fwrite(data, 1, n, f) == n;
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        unlink(tmp);
        return false;
    }
    return rename(tmp, path) == 0;
}

static bool name_safe(const char *name)
{
    if (!*name || strchr(name, '/') || strstr(name, "..")) return false;
    return true;
}

/* ── sockets ───────────────────────────────────────────────────────────── */

static bool send_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;
    while (n > 0 && !g_abort) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w > 0) {
            p += w;
            n -= (size_t)w;
            continue;
        }
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd = {fd, POLLOUT, 0};
            if (poll(&pfd, 1, SYNC_IO_TIMEOUT) <= 0) return false;
            continue;
        }
        return false;
    }
    return n == 0;
}

static bool sendf(int fd, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return false;
    if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
    return send_all(fd, buf, (size_t)n);
}

static bool read_exact(int fd, void *buf, size_t n)
{
    char *p = buf;
    while (n > 0 && !g_abort) {
        ssize_t r = recv(fd, p, n, 0);
        if (r > 0) {
            p += r;
            n -= (size_t)r;
            continue;
        }
        if (r == 0) return false;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            struct pollfd pfd = {fd, POLLIN, 0};
            if (poll(&pfd, 1, SYNC_IO_TIMEOUT) <= 0) return false;
            continue;
        }
        return false;
    }
    return n == 0;
}

static bool read_line(int fd, char *out, size_t cap)
{
    size_t i = 0;
    while (i + 1 < cap && !g_abort) {
        char c;
        if (!read_exact(fd, &c, 1)) return false;
        if (c == '\n') {
            out[i] = 0;
            return true;
        }
        if (c != '\r') out[i++] = c;
    }
    out[cap ? cap - 1 : 0] = 0;
    return false;
}

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Control lines (pairing confirmation, GO) can arrive long after we are ready:
 * both users have to press A.  Unlike read_line() this keeps polling and never
 * throws away a partially received line. */
static bool read_line_wait(int fd, char *out, size_t cap, int total_ms)
{
    size_t i = 0;
    long deadline = now_ms() + total_ms;
    while (i + 1 < cap && !g_abort) {
        struct pollfd pfd = {fd, POLLIN, 0};
        long left = deadline - now_ms();
        if (left <= 0) return false;
        int slice = left > 200 ? 200 : (int)left;
        int pr = poll(&pfd, 1, slice);
        if (pr < 0) return false;
        if (pr == 0) continue;
        char c;
        ssize_t r = recv(fd, &c, 1, 0);
        if (r == 0) return false;
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return false;
        }
        if (c == '\n') {
            out[i] = 0;
            return true;
        }
        if (c != '\r') out[i++] = c;
    }
    if (cap) out[cap - 1] = 0;
    return false;
}

static int tcp_connect_to(const char *addr, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, addr, &sa.sin_addr) != 1) {
        close(fd);
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
    if (rc != 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    struct pollfd pfd = {fd, POLLOUT, 0};
    if (poll(&pfd, 1, 4000) <= 0) {
        close(fd);
        return -1;
    }
    int err = 0;
    socklen_t len = sizeof(err);
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
    if (err != 0) {
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, flags);
    struct timeval tv = {SYNC_IO_TIMEOUT / 1000, (SYNC_IO_TIMEOUT % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    set_nosigpipe(fd);
    return fd;
}

/* ── discovery ─────────────────────────────────────────────────────────── */

static void peer_add(const char *name, const char *addr, int port)
{
    if (port <= 0 || strcmp(addr, "0.0.0.0") == 0) return;
    pthread_mutex_lock(&g_mu);
    long t = now_sec();
    for (int i = 0; i < g_peer_count; ++i) {
        if (strcmp(g_peers[i].addr, addr) == 0 && g_peers[i].port == port) {
            g_peers[i].seen = t;
            snprintf(g_peers[i].name, sizeof(g_peers[i].name), "%s", name);
            pthread_mutex_unlock(&g_mu);
            return;
        }
    }
    if (g_peer_count < SYNC_MAX_PEERS) {
        SyncPeer *p = &g_peers[g_peer_count++];
        snprintf(p->name, sizeof(p->name), "%s", name);
        snprintf(p->addr, sizeof(p->addr), "%s", addr);
        p->port = port;
        p->seen = t;
    }
    pthread_mutex_unlock(&g_mu);
}

static void peers_prune(void)
{
    pthread_mutex_lock(&g_mu);
    long t = now_sec();
    int n = 0;
    for (int i = 0; i < g_peer_count; ++i) {
        if (t - g_peers[i].seen <= 6) {
            if (i != n) g_peers[n] = g_peers[i];
            n++;
        }
    }
    g_peer_count = n;
    if (g_snap.peer_sel >= g_peer_count) g_snap.peer_sel = g_peer_count > 0 ? g_peer_count - 1 : 0;
    pthread_mutex_unlock(&g_mu);
}

static void peers_publish(void)
{
    pthread_mutex_lock(&g_mu);
    g_snap.peer_count = g_peer_count;
    for (int i = 0; i < g_peer_count && i < SYNC_MAX_PEERS; ++i) {
        snprintf(g_snap.peer_names[i], sizeof(g_snap.peer_names[i]), "%s", g_peers[i].name);
        snprintf(g_snap.peer_addrs[i], sizeof(g_snap.peer_addrs[i]), "%s:%d",
                 g_peers[i].addr, g_peers[i].port);
    }
    if (g_snap.phase == MUSEUM_SYNC_SEARCHING) {
        if (g_peer_count > 0)
            snprintf(g_snap.status, sizeof(g_snap.status),
                     "找到 %d 台设备，A 连接，上下选择", g_peer_count);
        else
            snprintf(g_snap.status, sizeof(g_snap.status),
                     "正在搜索同一网络中的太极…");
    }
    pthread_mutex_unlock(&g_mu);
}

static void udp_beacon(void)
{
    if (g_udp < 0) return;
    char msg[256];
    int n = snprintf(msg, sizeof(msg), "TS1|%s|%d|%s", g_self_name, g_listen_port, g_self_nonce);
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(SYNC_UDP_PORT);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    sendto(g_udp, msg, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to));
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sendto(g_udp, msg, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to));
}

static void udp_drain(void)
{
    for (;;) {
        char buf[512];
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        ssize_t n = recvfrom(g_udp, buf, sizeof(buf) - 1, 0,
                             (struct sockaddr *)&from, &fl);
        if (n <= 0) return;
        buf[n] = 0;
        char name[64] = "", nonce[24] = "";
        int port = 0;
        char *p = buf;
        char *save = NULL;
        char *tag = strtok_r(p, "|", &save);
        char *sname = strtok_r(NULL, "|", &save);
        char *sport = strtok_r(NULL, "|", &save);
        char *snonce = strtok_r(NULL, "|", &save);
        if (!tag || strcmp(tag, "TS1") != 0) continue;
        if (sname) snprintf(name, sizeof(name), "%s", sname);
        if (sport) port = atoi(sport);
        if (snonce) snprintf(nonce, sizeof(nonce), "%s", snonce);
        if (nonce[0] && strcmp(nonce, g_self_nonce) == 0) continue;
        char addr[64] = "";
        inet_ntop(AF_INET, &from.sin_addr, addr, sizeof(addr));
        if (!addr[0]) continue;
        peer_add(name[0] ? name : addr, addr, port);
    }
}

static void add_env_peer(void)
{
    const char *spec = getenv("TAIJI_SYNC_PEER");
    if (!spec || !*spec) return;
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", spec);
    char *colon = strrchr(buf, ':');
    if (!colon) return;
    *colon = 0;
    peer_add("测试对端", buf, atoi(colon + 1));
}

/* ── handshake / manifest ──────────────────────────────────────────────── */

static bool send_manifest(int fd, SyncList *l)
{
    if (!sendf(fd, "MAN\n")) return false;
    for (int i = 0; i < l->n; ++i) {
        SyncUnit *u = &l->v[i];
        if (!sendf(fd, "U|%s|%s|%ld|%ld|%016llx\n", u->kind, u->name,
                   u->size, u->mtime, u->hash))
            return false;
    }
    return sendf(fd, "END\n");
}

static bool recv_manifest(int fd, SyncList *l)
{
    char line[512];
    for (;;) {
        if (!read_line(fd, line, sizeof(line))) return false;
        if (strcmp(line, "END") == 0) return true;
        if (strncmp(line, "U|", 2) != 0) continue;
        char *save = NULL;
        strtok_r(line, "|", &save); /* U */
        char *kind = strtok_r(NULL, "|", &save);
        char *name = strtok_r(NULL, "|", &save);
        char *size = strtok_r(NULL, "|", &save);
        char *mtime = strtok_r(NULL, "|", &save);
        char *hash = strtok_r(NULL, "|", &save);
        if (!kind || !name) continue;
        SyncUnit *u = list_add(l);
        if (!u) return false;
        snprintf(u->kind, sizeof(u->kind), "%s", kind);
        snprintf(u->name, sizeof(u->name), "%s", name);
        u->size = size ? atol(size) : 0;
        u->mtime = mtime ? atol(mtime) : 0;
        u->hash = hash ? strtoull(hash, NULL, 16) : 0;
    }
}

static void build_local_units(SyncList *l)
{
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/saves", taiji_config_dir());
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.' || !name_safe(e->d_name)) continue;
            char path[768];
            snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
            long size = 0, mtime = 0;
            char *data = sync_read_file(path, &size, &mtime);
            if (!data) continue;
            SyncUnit *u = list_add(l);
            if (!u) { free(data); break; }
            snprintf(u->kind, sizeof(u->kind), "SAVE");
            snprintf(u->name, sizeof(u->name), "%s", e->d_name);
            u->size = size;
            u->mtime = mtime;
            u->hash = sync_hash(data, (size_t)size);
            u->data = data;
        }
        closedir(d);
    }
    if (g_fav_text) {
        SyncUnit *u = list_add(l);
        if (u) {
            snprintf(u->kind, sizeof(u->kind), "FAVORITES");
            snprintf(u->name, sizeof(u->name), "favorites");
            u->size = (long)strlen(g_fav_text);
            u->mtime = g_fav_mtime;
            u->hash = sync_hash(g_fav_text, (size_t)u->size);
            u->data = strdup(g_fav_text);
        }
    }
    if (g_set_text) {
        SyncUnit *u = list_add(l);
        if (u) {
            snprintf(u->kind, sizeof(u->kind), "SETTINGS");
            snprintf(u->name, sizeof(u->name), "settings");
            u->size = (long)strlen(g_set_text);
            u->mtime = g_set_mtime;
            u->hash = sync_hash(g_set_text, (size_t)u->size);
            u->data = strdup(g_set_text);
        }
    }
}

static int unit_age_cmp(SyncUnit *peer, SyncUnit *local)
{
    /* > 0: peer is newer and should be pulled. */
    if (!local) return 1;
    if (peer->mtime > local->mtime + 1) return 1;
    if (peer->hash == local->hash) return 0;
    if (peer->mtime < local->mtime - 1) return -1;
    return 0; /* same second, different bytes: keep local */
}

/* ── transfer ──────────────────────────────────────────────────────────── */

static bool receive_unit(int fd, const char *kind, const char *name, long size)
{
    if (size < 0 || size > SYNC_MAX_UNIT) return false;
    char *buf = malloc((size_t)size + 1);
    if (!buf) return false;
    if (size > 0 && !read_exact(fd, buf, (size_t)size)) {
        free(buf);
        return false;
    }
    buf[size] = 0;
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", taiji_config_dir());
    bool ok = true;
    if (strcmp(kind, "SAVE") == 0 && name_safe(name)) {
        char path[768];
        snprintf(path, sizeof(path), "%s/saves", dir);
        mkdir(path, 0755);
        snprintf(path, sizeof(path), "%s/saves/%s", dir, name);
        ok = write_atomic(path, buf, (size_t)size);
    } else if (strcmp(kind, "FAVORITES") == 0) {
        char path[768];
        snprintf(path, sizeof(path), "%s/sync_favorites.pending", dir);
        ok = write_atomic(path, buf, (size_t)size);
        if (ok) {
            pthread_mutex_lock(&g_mu);
            g_pending_fav = true;
            pthread_mutex_unlock(&g_mu);
        }
    } else if (strcmp(kind, "SETTINGS") == 0) {
        char path[768];
        snprintf(path, sizeof(path), "%s/sync_settings.pending", dir);
        ok = write_atomic(path, buf, (size_t)size);
        if (ok) {
            pthread_mutex_lock(&g_mu);
            g_pending_set = true;
            pthread_mutex_unlock(&g_mu);
        }
    }
    free(buf);
    return ok;
}

static void bump_progress(void)
{
    pthread_mutex_lock(&g_mu);
    if (g_snap.done < g_snap.total) g_snap.done++;
    pthread_mutex_unlock(&g_mu);
}

static bool request_pass(int fd, SyncList *mine, SyncList *theirs, int *want_idx, int want_n)
{
    (void)mine;
    if (!sendf(fd, "GETS\n")) return false;
    for (int i = 0; i < want_n; ++i) {
        SyncUnit *u = &theirs->v[want_idx[i]];
        if (!sendf(fd, "G|%s|%s\n", u->kind, u->name)) return false;
    }
    if (!sendf(fd, "END\n")) return false;
    for (int i = 0; i < want_n; ++i) {
        char line[512];
        if (!read_line(fd, line, sizeof(line))) return false;
        if (strncmp(line, "X|", 2) == 0) {
            bump_progress();
            continue;
        }
        if (strncmp(line, "D|", 2) != 0) return false;
        char *save = NULL;
        strtok_r(line, "|", &save);
        char *kind = strtok_r(NULL, "|", &save);
        char *name = strtok_r(NULL, "|", &save);
        char *size = strtok_r(NULL, "|", &save);
        if (!kind || !name) return false;
        if (!receive_unit(fd, kind, name, size ? atol(size) : 0)) return false;
        bump_progress();
    }
    char done[64];
    return read_line(fd, done, sizeof(done));
}

static bool serve_pass(int fd, SyncList *mine, SyncList *theirs, int *peer_want, int peer_n)
{
    (void)theirs;
    char line[512];
    if (!read_line(fd, line, sizeof(line)) || strcmp(line, "GETS") != 0) return false;
    for (;;) {
        if (!read_line(fd, line, sizeof(line))) return false;
        if (strcmp(line, "END") == 0) break;
        if (strncmp(line, "G|", 2) != 0) return false;
        char *save = NULL;
        strtok_r(line, "|", &save);
        char *kind = strtok_r(NULL, "|", &save);
        char *name = strtok_r(NULL, "|", &save);
        if (!kind || !name) return false;
        SyncUnit *u = list_find(mine, kind, name);
        if (!u) {
            if (!sendf(fd, "X|%s|%s\n", kind, name)) return false;
            continue;
        }
        if (!u->data) {
            char dir[512], path[768];
            snprintf(dir, sizeof(dir), "%s", taiji_config_dir());
            snprintf(path, sizeof(path), "%s/saves/%s", dir, name);
            u->data = sync_read_file(path, &u->size, &u->mtime);
        }
        if (!u->data) {
            if (!sendf(fd, "X|%s|%s\n", kind, name)) return false;
            continue;
        }
        if (!sendf(fd, "D|%s|%s|%ld\n", kind, name, u->size) ||
            !send_all(fd, u->data, (size_t)u->size))
            return false;
        bump_progress();
    }
    (void)peer_want;
    (void)peer_n;
    return sendf(fd, "DONE\n");
}

/* ── worker ────────────────────────────────────────────────────────────── */

static void close_conn(void)
{
    if (g_conn >= 0) {
        close(g_conn);
        g_conn = -1;
    }
}

static void sync_fail(const char *msg)
{
    close_conn();
    set_status("%s", msg);
    set_phase(MUSEUM_SYNC_ERROR);
}

/* Waits in the discovery loop until a peer connects to us or the user picks
 * one.  Fills g_peer_addr / g_peer_port and returns a connected socket. */
static int wait_for_connection(void)
{
    long start = now_sec();
    long last_beacon = 0;
    int wanted = -1;
    while (!g_abort) {
        long t = now_sec();
        if (t - last_beacon >= 1) {
            udp_beacon();
            last_beacon = t;
        }
        udp_drain();
        peers_prune();
        add_env_peer(); /* keep a test peer alive */
        peers_publish();

        if (g_listen >= 0) {
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            int fd = accept(g_listen, (struct sockaddr *)&from, &fl);
            if (fd >= 0) {
                struct timeval tv = {SYNC_IO_TIMEOUT / 1000, (SYNC_IO_TIMEOUT % 1000) * 1000};
                setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                set_nosigpipe(fd);
                return fd;
            }
        }

        pthread_mutex_lock(&g_mu);
        if (g_cmd == CMD_CONNECT) {
            g_cmd = CMD_NONE;
            wanted = g_snap.peer_sel;
        }
        pthread_mutex_unlock(&g_mu);
        if (wanted >= 0) {
            if (wanted >= g_peer_count) {
                set_status("请选择一台设备");
                wanted = -1;
                continue;
            }
            snprintf(g_peer_addr, sizeof(g_peer_addr), "%s", g_peers[wanted].addr);
            g_peer_port = g_peers[wanted].port;
            set_status("正在连接 %s…", g_peers[wanted].name);
            int fd = tcp_connect_to(g_peer_addr, g_peer_port);
            if (fd >= 0) return fd;
            set_status("连接失败，请重试");
            wanted = -1;
        }
        if (t - start > 600) {
            set_status("没有找到其他设备。确认两台掌机在同一 Wi-Fi 或热点下。");
        }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 200 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_mutex_lock(&g_mu);
        if (g_cmd == CMD_NONE)
            pthread_cond_timedwait(&g_cv, &g_mu, &ts);
        pthread_mutex_unlock(&g_mu);
    }
    return -1;
}

static int do_handshake(int fd)
{
    if (!sendf(fd, "TS1\nNAME %s\nNONCE %s\nEND\n", g_self_name, g_self_nonce))
        return 0;
    char line[256];
    snprintf(g_peer_name, sizeof(g_peer_name), "另一台掌机");
    g_peer_nonce[0] = 0;
    for (;;) {
        if (!read_line(fd, line, sizeof(line))) return 0;
        if (strcmp(line, "END") == 0) break;
        if (strncmp(line, "NAME ", 5) == 0)
            snprintf(g_peer_name, sizeof(g_peer_name), "%s", line + 5);
        else if (strncmp(line, "NONCE ", 6) == 0)
            snprintf(g_peer_nonce, sizeof(g_peer_nonce), "%s", line + 6);
    }
    if (!g_peer_nonce[0]) return 0;

    const char *a = g_self_nonce, *b = g_peer_nonce;
    char joined[64];
    if (strcmp(a, b) < 0) snprintf(joined, sizeof(joined), "%s|%s", a, b);
    else snprintf(joined, sizeof(joined), "%s|%s", b, a);
    unsigned code = (unsigned)(sync_hash(joined, strlen(joined)) % 10000u);
    pthread_mutex_lock(&g_mu);
    snprintf(g_snap.code, sizeof(g_snap.code), "%04u", code);
    pthread_mutex_unlock(&g_mu);
    set_status("确认两台掌机显示相同的配对码");
    set_phase(MUSEUM_SYNC_PAIRING);
    return 1;
}

static bool wait_pair_confirm(int fd)
{
    if (!wait_phase_cmd(MUSEUM_SYNC_PAIRING, CMD_CONFIRM, 120000))
        return false;
    if (!sendf(fd, "CONFIRM\n")) return false;
    char line[64];
    if (!read_line_wait(fd, line, sizeof(line), 120000) ||
        strcmp(line, "CONFIRM") != 0)
        return false;
    return true;
}


static void fill_review(SyncList *mine, SyncList *theirs, int *want, int *want_n,
                        int *peer_want, int *peer_n)
{
    *want_n = *peer_n = 0;
    for (int i = 0; i < theirs->n; ++i) {
        SyncUnit *p = &theirs->v[i];
        SyncUnit *m = list_find(mine, p->kind, p->name);
        if (unit_age_cmp(p, m) > 0) want[(*want_n)++] = i;
    }
    for (int i = 0; i < mine->n; ++i) {
        SyncUnit *m = &mine->v[i];
        SyncUnit *p = list_find(theirs, m->kind, m->name);
        if (unit_age_cmp(m, p) > 0) peer_want[(*peer_n)++] = i;
    }
    int rs = 0, rf = 0, rset = 0, ss = 0, sf = 0, sset = 0;
    for (int i = 0; i < *want_n; ++i) {
        const char *k = theirs->v[want[i]].kind;
        if (strcmp(k, "SAVE") == 0) rs++;
        else if (strcmp(k, "FAVORITES") == 0) rf++;
        else if (strcmp(k, "SETTINGS") == 0) rset++;
    }
    for (int i = 0; i < *peer_n; ++i) {
        const char *k = mine->v[peer_want[i]].kind;
        if (strcmp(k, "SAVE") == 0) ss++;
        else if (strcmp(k, "FAVORITES") == 0) sf++;
        else if (strcmp(k, "SETTINGS") == 0) sset++;
    }
    pthread_mutex_lock(&g_mu);
    g_snap.recv_saves = rs;
    g_snap.recv_fav = rf;
    g_snap.recv_settings = rset;
    g_snap.send_saves = ss;
    g_snap.send_fav = sf;
    g_snap.send_settings = sset;
    g_snap.total = *want_n + *peer_n;
    g_snap.done = 0;
    snprintf(g_snap.status, sizeof(g_snap.status),
             "接收 %d 存档 / %d 收藏 / %d 设置，发送 %d / %d / %d",
             rs, rf, rset, ss, sf, sset);
    pthread_mutex_unlock(&g_mu);
    set_phase(MUSEUM_SYNC_REVIEW);
}

static void do_transfer(int fd, SyncList *mine, SyncList *theirs,
                        int *want, int want_n, int *peer_want, int peer_n)
{
    set_phase(MUSEUM_SYNC_TRANSFER);
    set_status("正在同步…");
    bool first = strcmp(g_self_nonce, g_peer_nonce) < 0;
    bool ok;
    if (first) {
        ok = request_pass(fd, mine, theirs, want, want_n) &&
             serve_pass(fd, mine, theirs, peer_want, peer_n);
    } else {
        ok = serve_pass(fd, mine, theirs, peer_want, peer_n) &&
             request_pass(fd, mine, theirs, want, want_n);
    }
    if (!ok) {
        sync_fail("同步中断，请重试");
        return;
    }
    pthread_mutex_lock(&g_mu);
    g_snap.done = g_snap.total;
    snprintf(g_snap.status, sizeof(g_snap.status),
             g_snap.total > 0 ? "同步完成，共 %d 项" : "两台设备已经一致",
             g_snap.total);
    pthread_mutex_unlock(&g_mu);
    set_phase(MUSEUM_SYNC_DONE);
}

static void *sync_worker(void *arg)
{
    (void)arg;
    add_env_peer();
    peers_publish();

    int fd = wait_for_connection();
    if (fd < 0) {
        close_conn();
        return NULL;
    }
    g_conn = fd;

    if (!do_handshake(fd)) {
        sync_fail("连接握手失败");
        return NULL;
    }
    if (!wait_pair_confirm(fd)) {
        sync_fail("配对未确认");
        return NULL;
    }

    set_status("对比存档、收藏与设置…");
    SyncList mine = {0}, theirs = {0};
    build_local_units(&mine);
    if (!send_manifest(fd, &mine) || !recv_manifest(fd, &theirs)) {
        list_free(&mine);
        list_free(&theirs);
        sync_fail("读取设备清单失败");
        return NULL;
    }
    int *want = calloc((size_t)theirs.n + 1, sizeof(int));
    int *peer_want = calloc((size_t)mine.n + 1, sizeof(int));
    int want_n = 0, peer_n = 0;
    if (!want || !peer_want) {
        free(want);
        free(peer_want);
        list_free(&mine);
        list_free(&theirs);
        sync_fail("内存不足");
        return NULL;
    }
    fill_review(&mine, &theirs, want, &want_n, peer_want, &peer_n);

    if (!wait_phase_cmd(MUSEUM_SYNC_REVIEW, CMD_BEGIN, 180000)) {
        free(want);
        free(peer_want);
        list_free(&mine);
        list_free(&theirs);
        sync_fail("同步已取消");
        return NULL;
    }
    if (!sendf(fd, "GO\n")) {
        free(want);
        free(peer_want);
        list_free(&mine);
        list_free(&theirs);
        sync_fail("连接已断开");
        return NULL;
    }
    char line[64];
    if (!read_line_wait(fd, line, sizeof(line), 180000) || strcmp(line, "GO") != 0) {
        free(want);
        free(peer_want);
        list_free(&mine);
        list_free(&theirs);
        sync_fail("对方没有开始同步");
        return NULL;
    }

    do_transfer(fd, &mine, &theirs, want, want_n, peer_want, peer_n);

    free(want);
    free(peer_want);
    list_free(&mine);
    list_free(&theirs);
    close_conn();
    return NULL;
}

/* ── public API ────────────────────────────────────────────────────────── */

static void snapshot_reset(void)
{
    pthread_mutex_lock(&g_mu);
    memset(&g_snap, 0, sizeof(g_snap));
    g_snap.phase = MUSEUM_SYNC_SEARCHING;
    snprintf(g_snap.status, sizeof(g_snap.status), "正在搜索同一网络中的太极…");
    g_peer_count = 0;
    pthread_mutex_unlock(&g_mu);
}

void museum_sync_start(struct App *app)
{
    if (g_thread_live) return;
    g_app = app;
    g_abort = false;
    g_cmd = CMD_NONE;
    g_pending_fav = g_pending_set = false;

    char host[64] = "太极";
    if (gethostname(host, sizeof(host)) != 0 || !host[0]) snprintf(host, sizeof(host), "太极");
    host[sizeof(host) - 1] = 0;
    snprintf(g_self_name, sizeof(g_self_name), "太极 • %.40s", host);
    make_nonce(g_self_nonce, sizeof(g_self_nonce));
    g_peer_addr[0] = 0;
    g_peer_port = 0;
    g_peer_nonce[0] = 0;

    /* Capture the payloads on the UI thread so the worker never races the
     * library or config. */
    free(g_fav_text);
    free(g_set_text);
    g_fav_text = NULL;
    g_set_text = NULL;
    size_t cap = 4096 + (size_t)app->library.game_count * 64;
    char *fav = malloc(cap);
    if (fav) {
        size_t at = 0;
        for (int i = 0; i < app->library.game_count; ++i) {
            Game *g = &app->library.games[i];
            if (!g->favorite || !g->id) continue;
            int n = snprintf(fav + at, cap - at, "%s\n", g->id);
            if (n < 0 || (size_t)n >= cap - at) break;
            at += (size_t)n;
        }
        fav[at] = 0;
        g_fav_text = fav;
        g_fav_mtime = now_sec();
    }
    g_set_text = malloc(512);
    if (g_set_text) {
        snprintf(g_set_text, 512,
                 "theme=%d\ntheme_auto=%d\nlanguage=%d\nsound=%d\nvolume=%d\n"
                 "reduce_motion=%d\nswap_ab=%d\nswap_xy=%d\nswap_ps=%d\n"
                 "show_cover_panel=%d\nlow_power=%d\nscan_on_start=%d\n",
                 app->config.theme, app->config.theme_auto,
                 app->config.language, app->config.sound, app->config.volume,
                 app->config.reduce_motion, app->config.swap_ab,
                 app->config.swap_xy, app->config.swap_ps,
                 app->config.show_cover_panel, app->config.low_power,
                 app->config.scan_on_start);
        g_set_mtime = now_sec();
    }

    snapshot_reset();

    /* Sockets: UDP discovery + a listening TCP port advertised in the
     * beacon.  Initialise the config dir on this thread as well. */
    (void)taiji_config_dir();
    g_udp = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_udp >= 0) {
        int one = 1;
        setsockopt(g_udp, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        setsockopt(g_udp, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(SYNC_UDP_PORT);
        sa.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(g_udp, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
            close(g_udp);
            g_udp = -1;
        } else {
            int fl = fcntl(g_udp, F_GETFL, 0);
            fcntl(g_udp, F_SETFL, fl | O_NONBLOCK);
        }
    }
    g_listen = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen >= 0) {
        int one = 1;
        setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = 0;
        sa.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(g_listen, (struct sockaddr *)&sa, sizeof(sa)) == 0 &&
            listen(g_listen, 4) == 0) {
            socklen_t sl = sizeof(sa);
            getsockname(g_listen, (struct sockaddr *)&sa, &sl);
            g_listen_port = ntohs(sa.sin_port);
            int fl = fcntl(g_listen, F_GETFL, 0);
            fcntl(g_listen, F_SETFL, fl | O_NONBLOCK);
        } else {
            close(g_listen);
            g_listen = -1;
        }
    }

    if (pthread_create(&g_thread, NULL, sync_worker, NULL) == 0)
        g_thread_live = true;
    else
        set_phase(MUSEUM_SYNC_ERROR), set_status("无法启动同步线程");
}

void museum_sync_stop(void)
{
    if (!g_thread_live) return;
    pthread_mutex_lock(&g_mu);
    g_abort = true;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    pthread_join(g_thread, NULL);
    g_thread_live = false;
    close_conn();
    if (g_listen >= 0) { close(g_listen); g_listen = -1; }
    if (g_udp >= 0) { close(g_udp); g_udp = -1; }
    pthread_mutex_lock(&g_mu);
    g_snap.phase = MUSEUM_SYNC_IDLE;
    pthread_mutex_unlock(&g_mu);
}

bool museum_sync_running(void) { return g_thread_live; }

void museum_sync_snapshot(MuseumSyncSnapshot *out)
{
    if (!out) return;
    pthread_mutex_lock(&g_mu);
    *out = g_snap;
    pthread_mutex_unlock(&g_mu);
}

void museum_sync_select(int delta)
{
    pthread_mutex_lock(&g_mu);
    if (g_snap.phase == MUSEUM_SYNC_SEARCHING && g_peer_count > 0) {
        g_snap.peer_sel = (g_snap.peer_sel + delta + g_peer_count) % g_peer_count;
    }
    pthread_mutex_unlock(&g_mu);
}

void museum_sync_pick(int index)
{
    pthread_mutex_lock(&g_mu);
    if (g_snap.phase == MUSEUM_SYNC_SEARCHING && g_peer_count > 0) {
        if (index < 0) index = 0;
        if (index >= g_peer_count) index = g_peer_count - 1;
        g_snap.peer_sel = index;
    }
    pthread_mutex_unlock(&g_mu);
}

void museum_sync_connect(void)
{
    pthread_mutex_lock(&g_mu);
    if (g_snap.phase == MUSEUM_SYNC_SEARCHING) {
        g_cmd = CMD_CONNECT;
        pthread_cond_signal(&g_cv);
    }
    pthread_mutex_unlock(&g_mu);
}

void museum_sync_confirm(void)
{
    pthread_mutex_lock(&g_mu);
    if (g_snap.phase == MUSEUM_SYNC_PAIRING) {
        g_snap.local_ready = true;
        g_cmd = CMD_CONFIRM;
        pthread_cond_signal(&g_cv);
    }
    pthread_mutex_unlock(&g_mu);
}

void museum_sync_begin(void)
{
    pthread_mutex_lock(&g_mu);
    if (g_snap.phase == MUSEUM_SYNC_REVIEW) {
        g_snap.local_ready = true;
        g_cmd = CMD_BEGIN;
        pthread_cond_signal(&g_cv);
    }
    pthread_mutex_unlock(&g_mu);
}

/* ── applying results on the UI thread ─────────────────────────────────── */

static void apply_settings_text(struct App *app, const char *text)
{
    char *copy = strdup(text);
    if (!copy) return;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char *k = line;
        const char *v = eq + 1;
        if (strcmp(k, "theme") == 0) {
            int n = atoi(v);
            if (n >= 0 && n < theme_preset_count()) app->config.theme = n;
        } else if (strcmp(k, "theme_auto") == 0) {
            app->config.theme_auto = atoi(v) != 0;
        } else if (strcmp(k, "language") == 0) {
            app->config.language = atoi(v) == 1 ? 1 : 0;
        } else if (strcmp(k, "sound") == 0) {
            app->config.sound = atoi(v) != 0;
        } else if (strcmp(k, "volume") == 0) {
            int n = atoi(v);
            app->config.volume = n < 0 ? 0 : (n > 100 ? 100 : n);
        } else if (strcmp(k, "reduce_motion") == 0) {
            app->config.reduce_motion = atoi(v) != 0;
        } else if (strcmp(k, "swap_ab") == 0) {
            app->config.swap_ab = atoi(v) != 0;
        } else if (strcmp(k, "swap_xy") == 0) {
            app->config.swap_xy = atoi(v) != 0;
        } else if (strcmp(k, "swap_ps") == 0) {
            app->config.swap_ps = atoi(v) != 0;
        } else if (strcmp(k, "show_cover_panel") == 0) {
            app->config.show_cover_panel = atoi(v) != 0;
        } else if (strcmp(k, "low_power") == 0) {
            app->config.low_power = atoi(v) != 0;
        } else if (strcmp(k, "scan_on_start") == 0) {
            app->config.scan_on_start = atoi(v) != 0;
        }
    }
    free(copy);
    app_sync_apply_settings(app);
}

void museum_sync_poll(struct App *app)
{
    if (!app) return;
    bool fav = false, set = false;
    pthread_mutex_lock(&g_mu);
    if (g_pending_fav) { g_pending_fav = false; fav = true; }
    if (g_pending_set) { g_pending_set = false; set = true; }
    pthread_mutex_unlock(&g_mu);
    if (!fav && !set) return;

    char path[768];
    if (fav) {
        snprintf(path, sizeof(path), "%s/sync_favorites.pending", taiji_config_dir());
        long size = 0;
        char *text = sync_read_file(path, &size, NULL);
        if (text) {
            app_sync_apply_favorites(app, text);
            free(text);
        }
        unlink(path);
    }
    if (set) {
        snprintf(path, sizeof(path), "%s/sync_settings.pending", taiji_config_dir());
        long size = 0;
        char *text = sync_read_file(path, &size, NULL);
        if (text) {
            apply_settings_text(app, text);
            free(text);
        }
        unlink(path);
    }
}
