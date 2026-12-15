/* WSOCK32 (multiplayer over TCP/IP) on the host's sockets.
 *
 * The game (1.0 0x4a7320 UDP, 0x4a78b0 IPX) makes non-blocking datagram sockets: socket(AF_INET, SOCK_DGRAM), bind to
 * a port on INADDR_ANY, SO_BROADCAST, FIONBIO; then polls recvfrom (WSAEWOULDBLOCK 10035 = nothing yet) and sendto.
 * The host's name and address come from gethostname/gethostbyname, a typed host name from inet_addr or
 * WSAAsyncGetHostByName (answered with a window message). It never blocks, so the cooperative guest threads are
 * not a problem. IPX (AF_IPX 6) fails with WSAEAFNOSUPPORT, as on a machine without IPX. Modem play (TAPI) stays
 * unavailable.
 *
 * Guest SOCKETs are small numbers (1..MAXS) indexing host sockets. Structures are converted field by field:
 * sockaddr_in (family u16 LE, port and address in network order) has the same layout on all three, but the option
 * levels and names (SOL_SOCKET 0xffff, SO_BROADCAST 0x20...) and error codes are Winsock's.
 *
 * Every datagram carries this build's ViperRecomp version after the game's data (trailer: version text, its length,
 * "VRN1"). A datagram without it, or with another version, is dropped and an on-screen notice names the sender and
 * its version (sdl.c draws net_notice()): all players need the same ViperRecomp version, as the game itself needs
 * the same game version.
 *
 * VIPER_NET_BIND=a.b.c.d binds to that local address instead of INADDR_ANY (for testing two games on one machine:
 * 127.0.0.1 and 127.0.0.2; this machine's name then resolves to it too). VIPER_NET_DEBUG=1 logs every call. */
#define _GNU_SOURCE
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET hsock;
#define HBAD INVALID_SOCKET
#define herr() WSAGetLastError()
#define hclose closesocket
#else
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
typedef int hsock;
#define HBAD (-1)
#define herr() errno
#define hclose close
#endif
#include "rt.h"
#include "shim.h"
#include <stdio.h>
#include <SDL3/SDL.h>
#include <stdlib.h>
#include <string.h>

extern void msg_post(u32 hwnd, u32 msg, u32 wp, u32 lp);

#define MAXS 32
static hsock socks[MAXS + 1];
static int sused[MAXS + 1];
static u32 wsa_err;
static int dbg = -1;
#define LOG(...) do { if (dbg < 0) dbg = getenv("VIPER_NET_DEBUG") != NULL; if (dbg) fprintf(stderr, "[net] " __VA_ARGS__); } while (0)

/* Winsock error codes (Windows' headers define the same names) */
#define W_EINTR 10004u
#define W_EACCES 10013u
#define W_EFAULT 10014u
#define W_EINVAL 10022u
#define W_EMFILE 10024u
#define W_EWOULDBLOCK 10035u
#define W_ENOTSOCK 10038u
#define W_EMSGSIZE 10040u
#define W_EPROTONOSUPPORT 10043u
#define W_EAFNOSUPPORT 10047u
#define W_EADDRINUSE 10048u
#define W_EADDRNOTAVAIL 10049u
#define W_ENETDOWN 10050u
#define W_ENETUNREACH 10051u
#define W_ECONNRESET 10054u
#define W_ENOBUFS 10055u
#define W_ECONNREFUSED 10061u
#define W_EHOSTUNREACH 10065u
#define W_HOST_NOT_FOUND 11001u

static u32 map_err(int e) {
#ifdef _WIN32
    return (u32)e;                                  /* already a Winsock code */
#else
    switch (e) {
    case EAGAIN: return W_EWOULDBLOCK;
    case EINTR: return W_EINTR;
    case EBADF: return W_ENOTSOCK;
    case EACCES: case EPERM: return W_EACCES;
    case EFAULT: return W_EFAULT;
    case EMFILE: case ENFILE: return W_EMFILE;
    case EMSGSIZE: return W_EMSGSIZE;
    case EAFNOSUPPORT: return W_EAFNOSUPPORT;
    case EPROTONOSUPPORT: return W_EPROTONOSUPPORT;
    case EADDRINUSE: return W_EADDRINUSE;
    case EADDRNOTAVAIL: return W_EADDRNOTAVAIL;
    case ENETDOWN: return W_ENETDOWN;
    case ENETUNREACH: return W_ENETUNREACH;
    case EHOSTUNREACH: return W_EHOSTUNREACH;
    case ECONNRESET: return W_ECONNRESET;
    case ECONNREFUSED: return W_ECONNREFUSED;
    case ENOBUFS: case ENOMEM: return W_ENOBUFS;
    default: return W_EINVAL;
    }
#endif
}
static u32 fail(u32 e) { wsa_err = e; return 0xffffffffu; }
static u32 fail_host(void) { return fail(map_err(herr())); }

/* a socket is open: the game is in multiplayer (the Multiplayer screen opens one, leaving it closes it). camera.c then
 * keeps the original fixed 16 ms physics steps at SYNC/MAX: with one step per frame the players' games disagree */
int net_active(void) { for (int s = 1; s <= MAXS; s++) if (sused[s]) return 1; return 0; }
static hsock *get(u32 s) { return (s >= 1 && s <= MAXS && sused[s]) ? &socks[s] : NULL; }

/* guest sockaddr_in <-> host */
static int addr_in(u32 g, u32 len, struct sockaddr_in *h) {
    if (!g || len < 8 || R16(g) != 2) return 0;
    memset(h, 0, sizeof *h); h->sin_family = AF_INET;
    memcpy(&h->sin_port, GS(g + 2), 2); memcpy(&h->sin_addr, GS(g + 4), 4);
    return 1;
}
static void addr_out(u32 g, const struct sockaddr_in *h) {
    W16(g, 2); memcpy(GS(g + 2), &h->sin_port, 2); memcpy(GS(g + 4), &h->sin_addr, 4); memset(GS(g + 8), 0, 8);
}
static const char *fmt(const struct sockaddr_in *h) {
    static char b[2][32]; static int k; k ^= 1;
    const u8 *a = (const u8 *)&h->sin_addr; snprintf(b[k], 32, "%u.%u.%u.%u:%u", a[0], a[1], a[2], a[3], ntohs(h->sin_port)); return b[k];
}

static int started;
SHIM(WSAStartup, 2) {                           /* (version, WSADATA*) */
    if (!started) {
#ifdef _WIN32
        WSADATA w; if (WSAStartup(MAKEWORD(2, 2), &w)) { LOG("WSAStartup failed\n"); return 10091; }
#endif
        started = 1;
    }
    u32 d = A(1);
    if (d) {                                        /* WSADATA: wVersion, wHighVersion, szDescription[257], szSystemStatus[129], iMaxSockets, iMaxUdpDg, lpVendorInfo */
        memset(GS(d), 0, 400);
        W16(d, 0x0101); W16(d + 2, 0x0101);
        strcpy((char *)GS(d + 4), "ViperRecomp sockets");
        strcpy((char *)GS(d + 4 + 257), "Running");
        W16(d + 4 + 257 + 129, MAXS); W16(d + 4 + 257 + 129 + 2, 65467);
    }
    LOG("WSAStartup(%x)\n", A(0));
    return 0;
}
SHIM(WSACleanup, 0) { return 0; }
SHIM(WSAGetLastError, 0) { return wsa_err; }

SHIM(socket, 3) {                               /* (af, type, protocol) */
    u32 af = A(0), type = A(1), proto = A(2);
    LOG("socket(%u, %u, %u)\n", af, type, proto);
    if (af != 2) return fail(W_EAFNOSUPPORT);      /* AF_INET only (no IPX) */
    int ht = type == 1 ? SOCK_STREAM : type == 2 ? SOCK_DGRAM : -1;
    if (ht < 0) return fail(W_EPROTONOSUPPORT);
    u32 s; for (s = 1; s <= MAXS && sused[s]; s++) ;
    if (s > MAXS) return fail(W_EMFILE);
    hsock h = socket(AF_INET, ht, proto == 17 || proto == 6 ? (int)proto : 0);
    if (h == HBAD) return fail_host();
    socks[s] = h; sused[s] = 1;
    return s;
}
SHIM(closesocket, 1) {
    hsock *h = get(A(0)); if (!h) return fail(W_ENOTSOCK);
    LOG("closesocket(%u)\n", A(0));
    hclose(*h); sused[A(0)] = 0; return 0;
}
SHIM(bind, 3) {                                 /* (s, sockaddr*, len) */
    hsock *h = get(A(0)); if (!h) return fail(W_ENOTSOCK);
    struct sockaddr_in a; if (!addr_in(A(1), A(2), &a)) return fail(W_EFAULT);
    const char *b = getenv("VIPER_NET_BIND");
    if (b && a.sin_addr.s_addr == htonl(INADDR_ANY)) inet_pton(AF_INET, b, &a.sin_addr);
    int r = bind(*h, (struct sockaddr *)&a, sizeof a);
    LOG("bind(%u, %s) = %d\n", A(0), fmt(&a), r);
    return r ? fail_host() : 0;
}
SHIM(setsockopt, 5) {                           /* (s, level, name, value*, len) */
    hsock *h = get(A(0)); if (!h) return fail(W_ENOTSOCK);
    u32 lvl = A(1), name = A(2), v = A(3), len = A(4);
    int val = (v && len >= 4) ? (int)R32(v) : (v && len >= 1 ? R8(v) : 0);
    int hn = -1;
    if (lvl == 0xffff) switch (name) {
        case 0x20: hn = SO_BROADCAST; break;
        case 0x04: hn = SO_REUSEADDR; break;
        case 0x1001: hn = SO_SNDBUF; break;
        case 0x1002: hn = SO_RCVBUF; break;
        case 0x08: hn = SO_KEEPALIVE; break;
    }
    LOG("setsockopt(%u, %x, %x, %d)\n", A(0), lvl, name, val);
    if (hn < 0) return 0;                           /* anything else: accepted, ignored */
    return setsockopt(*h, SOL_SOCKET, hn, (const char *)&val, sizeof val) ? fail_host() : 0;
}
SHIM(getsockopt, 5) {                           /* (s, level, name, value*, len*) */
    hsock *h = get(A(0)); if (!h) return fail(W_ENOTSOCK);
    LOG("getsockopt(%u, %x, %x)\n", A(0), A(1), A(2));
    if (A(1) == 0xffff && A(2) == 0x1008 && A(3) && A(4)) { W32(A(3), 2); W32(A(4), 4); return 0; }   /* SO_TYPE: dgram */
    return fail(W_EINVAL);
}
SHIM(ioctlsocket, 3) {                          /* (s, cmd, u32 *arg) */
    hsock *h = get(A(0)); if (!h) return fail(W_ENOTSOCK);
    u32 cmd = A(1), p = A(2);
    LOG("ioctlsocket(%u, %x, %u)\n", A(0), cmd, p ? R32(p) : 0);
    if (cmd == 0x8004667eu) {                       /* FIONBIO */
        u32 on = p ? R32(p) : 0;
#ifdef _WIN32
        u_long m = on; return ioctlsocket(*h, FIONBIO, &m) ? fail_host() : 0;
#else
        int fl = fcntl(*h, F_GETFL, 0); if (fl < 0) return fail_host();
        return fcntl(*h, F_SETFL, on ? fl | O_NONBLOCK : fl & ~O_NONBLOCK) ? fail_host() : 0;
#endif
    }
    if (cmd == 0x4004667fu) {                       /* FIONREAD */
#ifdef _WIN32
        u_long n = 0; if (ioctlsocket(*h, FIONREAD, &n)) return fail_host();
#else
        int n = 0; if (ioctl(*h, FIONREAD, &n)) return fail_host();
#endif
        if (p) W32(p, (u32)n);
        return 0;
    }
    return fail(W_EINVAL);
}
/* ---- ViperRecomp version check: a trailer on every datagram ---- */
#ifndef VIPER_VERSION
#define VIPER_VERSION "unknown"
#endif
#define VMAGIC "VRN1"
#define VMAX 48                                  /* longest version text sent */
static unsigned char pkt[65536 + VMAX + 8];
static char notice[160]; static u64 notice_ms;
const char *net_version(void) { return VIPER_VERSION; }
/* the notice to show, or NULL: for 10 s after the last datagram from another version */
const char *net_notice(void) { return notice[0] && SDL_GetTicks() - notice_ms < 10000 ? notice : NULL; }
static void mismatch(const struct sockaddr_in *a, const char *ver) {
    char ip[INET_ADDRSTRLEN]; inet_ntop(AF_INET, &a->sin_addr, ip, sizeof ip);
    char n[160];
    if (ver) snprintf(n, sizeof n, "%s runs ViperRecomp %s, this is %s.\nAll players need the same ViperRecomp version.", ip, ver, VIPER_VERSION);
    else snprintf(n, sizeof n, "%s runs another build of Viper Racing (not ViperRecomp %s).\nAll players need the same ViperRecomp version.", ip, VIPER_VERSION);
    if (strcmp(n, notice)) fprintf(stderr, "[net] dropped: %s\n", n);
    strcpy(notice, n); notice_ms = SDL_GetTicks();
}

SHIM(sendto, 6) {                               /* (s, buf, len, flags, to*, tolen) */
    hsock *h = get(A(0)); if (!h) return fail(W_ENOTSOCK);
    u32 len = A(2); if (len > 65536) return fail(W_EMSGSIZE);
    size_t vl = strlen(VIPER_VERSION); if (vl > VMAX) vl = VMAX;
    memcpy(pkt, GS(A(1)), len); memcpy(pkt + len, VIPER_VERSION, vl); pkt[len + vl] = (unsigned char)vl;
    memcpy(pkt + len + vl + 1, VMAGIC, 4);
    int tot = (int)(len + vl + 5);
    struct sockaddr_in a; int ok = addr_in(A(4), A(5), &a);
    long r = ok ? (long)sendto(*h, (const char *)pkt, tot, 0, (struct sockaddr *)&a, sizeof a)
                : (long)send(*h, (const char *)pkt, tot, 0);
    LOG("sendto(%u, %u bytes, %s) = %ld\n", A(0), len, ok ? fmt(&a) : "-", r);
    return r < 0 ? fail_host() : len;
}
SHIM(recvfrom, 6) {                             /* (s, buf, len, flags, from*, fromlen*) */
    hsock *h = get(A(0)); if (!h) return fail(W_ENOTSOCK);
    for (;;) {
        struct sockaddr_in a; memset(&a, 0, sizeof a);
        socklen_t al = sizeof a;
        long r = (long)recvfrom(*h, (char *)pkt, (int)sizeof pkt, 0, (struct sockaddr *)&a, &al);
        if (r < 0) { u32 e = map_err(herr()); if (e != W_EWOULDBLOCK) LOG("recvfrom(%u) error %u\n", A(0), e); return fail(e); }
        /* the trailer: ... version[n] n "VRN1" */
        if (r < 5 || memcmp(pkt + r - 4, VMAGIC, 4) || pkt[r - 5] > VMAX || (long)pkt[r - 5] + 5 > r) { mismatch(&a, NULL); continue; }
        size_t vl = pkt[r - 5]; long len = r - 5 - (long)vl;
        char ver[VMAX + 1]; memcpy(ver, pkt + len, vl); ver[vl] = 0;
        if (strcmp(ver, VIPER_VERSION)) {
            mismatch(&a, ver);
            /* tell the sender too (once a second): a datagram of only the trailer, which is never answered */
            static u64 last; if (len > 0 && SDL_GetTicks() - last >= 1000) { last = SDL_GetTicks();
                size_t ml = strlen(VIPER_VERSION); if (ml > VMAX) ml = VMAX;
                unsigned char t[VMAX + 5]; memcpy(t, VIPER_VERSION, ml); t[ml] = (unsigned char)ml; memcpy(t + ml + 1, VMAGIC, 4);
                sendto(*h, (const char *)t, (int)ml + 5, 0, (struct sockaddr *)&a, sizeof a); }
            continue;
        }
        if (len == 0) continue;                    /* a version-only datagram from the same version: nothing for the game */
        if ((u32)len > A(2)) len = A(2);          /* truncated, as Winsock does with a short buffer */
        memcpy(GS(A(1)), pkt, (size_t)len);
        if (A(4) && A(5) && R32(A(5)) >= 16) { addr_out(A(4), &a); W32(A(5), 16); }
        LOG("recvfrom(%u) = %ld bytes from %s\n", A(0), len, fmt(&a));
        return (u32)len;
    }
}

SHIM(gethostname, 2) {                          /* (buf, len) */
    char n[256] = "localhost"; gethostname(n, sizeof n); n[255] = 0;
    if (strlen(n) + 1 > A(1)) return fail(W_EFAULT);
    strcpy((char *)GS(A(0)), n); LOG("gethostname = %s\n", n); return 0;
}

/* resolve an IPv4 name: up to 8 addresses (network order); the local host's name gives its non-loopback addresses */
static int resolve(const char *name, u32 *out, int max) {
    const char *bind_to = getenv("VIPER_NET_BIND");    /* testing: this machine's name gives the bind address */
    if (bind_to) { char hn[256]; struct in_addr a;
        if (!gethostname(hn, sizeof hn) && !strcasecmp(hn, name) && inet_pton(AF_INET, bind_to, &a) == 1) { out[0] = a.s_addr; return 1; } }
    struct addrinfo hint, *res = NULL, *r; memset(&hint, 0, sizeof hint); hint.ai_family = AF_INET; hint.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(name, NULL, &hint, &res) || !res) return 0;
    int n = 0, loop = 0;
    for (r = res; r && n < max; r = r->ai_next) {
        u32 a = ((struct sockaddr_in *)r->ai_addr)->sin_addr.s_addr; int k;
        for (k = 0; k < n && out[k] != a; k++) ;
        if (k < n) continue;
        if ((ntohl(a) >> 24) == 127) { loop = 1; continue; }        /* loopback last */
        out[n++] = a;
    }
    freeaddrinfo(res);
    if (!n && loop) out[n++] = htonl(0x7f000001);
    if (!n) return 0;
#ifndef _WIN32
    if (n == 1 && (ntohl(out[0]) >> 24) == 127) {                    /* this machine's name -> its LAN address */
        char hn[256]; if (!gethostname(hn, sizeof hn) && !strcasecmp(hn, name)) {
            hsock t = socket(AF_INET, SOCK_DGRAM, 0);
            if (t != HBAD) {
                struct sockaddr_in d; memset(&d, 0, sizeof d); d.sin_family = AF_INET; d.sin_port = htons(9); inet_pton(AF_INET, "192.0.2.1", &d.sin_addr);
                struct sockaddr_in l; socklen_t ll = sizeof l;
                if (!connect(t, (struct sockaddr *)&d, sizeof d) && !getsockname(t, (struct sockaddr *)&l, &ll) && l.sin_addr.s_addr) out[0] = l.sin_addr.s_addr;
                hclose(t);
            }
        }
    }
#endif
    return n;
}
/* a Winsock hostent at g (size bytes): h_name, h_aliases, h_addrtype (s16), h_length (s16), h_addr_list, then the data */
static u32 put_hostent(u32 g, u32 size, const char *name, const u32 *addr, int n) {
    u32 need = 16 + 4 + 4 * (n + 1) + 4 * n + (u32)strlen(name) + 1;
    if (size < need) return need;
    u32 aliases = g + 16, list = aliases + 4, data = list + 4 * (n + 1), nm = data + 4 * n;
    W32(aliases, 0);
    for (int i = 0; i < n; i++) { W32(list + 4 * i, data + 4 * i); memcpy(GS(data + 4 * i), &addr[i], 4); }
    W32(list + 4 * n, 0);
    strcpy((char *)GS(nm), name);
    W32(g, nm); W32(g + 4, aliases); W16(g + 8, 2); W16(g + 10, 4); W32(g + 12, list);
    return need;
}
SHIM(gethostbyname, 1) {
    static u32 buf; if (!buf) buf = gh_alloc(512, 1);
    const char *name = (const char *)GS(A(0)); u32 addr[8];
    int n = resolve(name, addr, 8);
    LOG("gethostbyname(%s) = %d address(es)%s\n", name, n, n ? "" : " (not found)");
    if (!n) { wsa_err = W_HOST_NOT_FOUND; return 0; }
    put_hostent(buf, 512, name, addr, n);
    return buf;
}
SHIM(inet_addr, 1) {
    struct in_addr a; const char *s = (const char *)GS(A(0));
    u32 r = inet_pton(AF_INET, s, &a) == 1 ? a.s_addr : 0xffffffffu;
    LOG("inet_addr(%s) = %08x\n", s, r);
    return r;
}
SHIM(WSAAsyncGetHostByName, 5) {                /* (hwnd, msg, name, buf, buflen): resolved now, answered by a message */
    static u32 next = 0x1000;
    u32 hwnd = A(0), msg = A(1), buf = A(3), len = A(4), handle = next++;
    const char *name = (const char *)GS(A(2)); u32 addr[8];
    int n = resolve(name, addr, 8); u32 e = 0, need = 0;
    if (!n) e = W_HOST_NOT_FOUND;
    else { need = put_hostent(buf, len, name, addr, n); if (need > len) e = W_ENOBUFS; }
    LOG("WSAAsyncGetHostByName(%s) = %d address(es), error %u\n", name, n, e);
    msg_post(hwnd, msg, handle, (e << 16) | (need & 0xffff));
    return handle;
}
SHIM(WSACancelAsyncRequest, 1) { return 0; }
