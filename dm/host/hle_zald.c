// Local play (nn::ldn) over ZA Recomp's local-wireless protocol: the phones, and ZA Recomp PCs (Pokémon Legends: Z-A 2.0.2) on the same network or VPN, play as
// consoles in range. The protocol is ZA Recomp's (MIT, Hexveil404/PokeZ-ARecomp, runtime/services/net.c), so this side speaks it packet for packet:
//   · the "air": one UDP socket per running game on ports 47810..47817 (the first free one: two copies of the app on one phone each get their own). Every packet
//     starts with a header {magic "ZALD" u32, sender's random id u32, type u8, node u8, body length u16} (little-endian, as both sides are)
//   · a host announces its NetworkInfo (TP_ADV, 0x480 bytes: the game's advertise data, its link code, inside) every 200 ms to the other ports on this phone, the
//     Wi-Fi network's broadcast, the friends' addresses (DM_LDN_PEERS: a VPN such as Tailscale carries no broadcasts) and its members; a scan sends TP_PROBE so every
//     host answers at once, and returns what was heard in the last 1.5 s that passes the game's filter
//   · joining: TP_CONNECT {session id 0x10, user name 0x20, local communication version u16 (+ the game's passphrase, ours only: a ZA Recomp host ignores it)} →
//     TP_ACCEPT (node id in the header, the NetworkInfo with the new node) or TP_REFUSE; the host then sends every member the node list (TP_NETINFO) whenever it changes.
//     TP_LEAVE: a station leaving; TP_CLOSE: the host closing the network. A station that hears nothing from its host for 5 s has lost it (signal lost)
//   · the game's own traffic (Pia: trades, battles) runs on a virtual network, 10.114.0.<node + 1>/24: a datagram is a TP_DATA {source ip u32, source port u16,
//     destination port u16, destination ip u32, payload}; a station sends everything to its host, the host delivers it or passes it on (a star, as on the real local
//     wireless). Over 1100 bytes it goes in pieces (TP_FRAG {message id u16, index u8, count u8, piece}) so a VPN's smaller packets never need IP fragments
// The game's sockets (hle_net.c) on the virtual network are the phone's own UDP sockets bound to its loopback: a datagram for one comes from a small local sender standing
// for the remote member's address and port, so the game's poll / blocking / timeouts work as on any socket; recvfrom and getsockname report the virtual addresses.
// When the network is lost, those sockets fail (ENETDOWN), as on the Switch: that is how the game's session library learns the session is over.
// Chosen by hle_ldn.c at Initialize (not in an online room; DM_LDN_PROTO=old keeps the earlier protocol, PKLDN1). Off while mods or cheats are on (hle_ldn.c).
#include "hle.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "ldn_info.h"

enum { ST_NONE, ST_INIT, ST_AP, ST_AP_CREATED, ST_STATION, ST_CONNECTED, ST_ERROR };   // nn::ldn::State
enum { NI_SIZE = 0x480, LDN = 0x50, NODES = LDN + 0x18, NODE = 0x40, MAXN = 8, ADVSIZE = LDN + 0x21a, ADV = LDN + 0x21c };
enum { TP_ADV = 1, TP_CONNECT, TP_ACCEPT, TP_REFUSE, TP_NETINFO, TP_LEAVE, TP_CLOSE, TP_DATA, TP_PROBE, TP_FRAG, TP_ALIVE };
#define TP_PORT 47810
#define TP_MAGIC 0x444C415Au   // "ZALD"
#define VIP_BASE 0x0A720000u   // 10.114.0.0/24, numeric (a.b.c.d = a << 24 | ...)
#define VIP_BCAST (VIP_BASE | 0xFFu)
#define FRAG_MAX 1100
#define HOST_TIMEOUT_MS 5000
#define ROOM_TIMEOUT_MS 15000   // through an online room (OnlineBridge.java): a phone that changes networks is back within a few seconds, its place in the room kept
#define ALIVE_MS 1000
#define MUTE_MS 30000        // a player who joined and never sent anything (not one of ours: no TP_ALIVE): the seat is freed
#define QUIET_MS 120000      // and one without TP_ALIVE who fell silent
#define HEARD_MS 1500        // a network heard this recently is still around (a host announces 5 times a second)
#define ROOM_HEARD_MS 3500   // through an online room: once a second at most, and the way there is longer
typedef struct { uint32_t magic, from; uint8_t type, node; uint16_t len; } TpHdr;
typedef struct sockaddr_in Addr;

void ldn_signal_event(void);   // hle_ldn.c: the game's state change event

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int g_st = ST_NONE, g_reason, g_node = -1, g_tp = -1, g_answer, g_lan;   // g_answer: a join's reply (0 waiting, 1 accepted, -1 refused)
static uint16_t g_port; static uint32_t g_id, g_vip;
static uint8_t g_ni[NI_SIZE], g_pass[2 + 0x40];     // the network (ours as host, the one joined as station); the game's passphrase (size u16, bytes), checked when a station sends one
static Addr g_member[MAXN], g_host; static uint64_t g_host_heard; static uint32_t g_member_id[MAXN]; static uint64_t g_joined_at[MAXN]; static int g_joining;   // g_joining: a join waits for its answer (zald_connect)
// A member's sign of life (TP_ALIVE, ours only: ZA Recomp and our 1.2.0 ignore it, and send none): once a second to the host. A member that has sent one and then
//   falls silent is gone (its app killed, its battery empty: no TP_LEAVE ever came): its place in the raid is freed. One that never sent any gets far longer (MUTE_MS, QUIET_MS)
static uint64_t g_heard_at[MAXN]; static uint8_t g_beats[MAXN]; static uint64_t g_missing;   // g_missing: since when the host's list has lacked us
static uint64_t g_mods, g_mods_of[MAXN]; static uint8_t g_mods_known[MAXN];   // each player's mods and cheats as one value (Together.java; 0: none), carried by TP_ALIVE both ways: only told to the players, never a reason to refuse
static struct { Addr a; uint64_t until; } g_sent_away[8];   // players the host removed (dm_ldn_kick): not let in again for a minute (the game asks again by itself at once)
static uint64_t g_comm;   // the game's own LocalCommunicationId, once it has hosted or searched
static char g_peers[1024]; static int g_peers_set;   // the friends' addresses, set while playing (else DM_LDN_PEERS)
static struct { uint8_t ni[NI_SIZE]; Addr from; uint64_t at; } g_heard[8];
static Addr g_tgt[48]; static int g_ntgt;   // where announcements go
static struct { uint64_t tx, rx, frag_tx, frag_rx, bad; } g_stat;

static uint64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000; }
static int same(const Addr *a, const Addr *b) { return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port; }
static const char *astr(const Addr *a) { static __thread char s[2][32]; static __thread int k; k ^= 1; char ip[20]; inet_ntop(AF_INET, &a->sin_addr, ip, sizeof ip); snprintf(s[k], sizeof s[k], "%s:%u", ip, ntohs(a->sin_port)); return s[k]; }
static uint8_t *node_at(uint8_t *ni, int k) { return ni + NODES + NODE * k; }
static int node_on(const uint8_t *ni, int k) { return ni[NODES + NODE * k + 0xb] != 0; }
static int by_room(const Addr *a) { unsigned p = ntohs(a->sin_port); return a->sin_addr.s_addr == htonl(INADDR_LOOPBACK) && (p < TP_PORT || p >= TP_PORT + 8); }   // (OnlineBridge's socket for a player)
// (the player the host removed: by address, so another port does not let them in again; through an online room every player has the same address and a port of their own)
static int same_player(const Addr *a, const Addr *b) { return a->sin_addr.s_addr == b->sin_addr.s_addr && (a->sin_addr.s_addr != htonl(INADDR_LOOPBACK) || a->sin_port == b->sin_port); }
static uint64_t silence(const Addr *a) { return by_room(a) ? ROOM_TIMEOUT_MS : HOST_TIMEOUT_MS; }
static void recount(uint8_t *ni) { int c = 0; for (int k = 0; k < MAXN; k++) c += node_on(ni, k); ni[LDN + 0x17] = (uint8_t)c; }
// NodeInfo 0x40: Ipv4 u32, Mac 6, NodeId +0xa, IsConnected +0xb, UserName 0x21 +0xc, LocalCommunicationVersion s16 +0x2e (ZA Recomp writes it at +0x30: both, so either side reads it)
static void node_fill(uint8_t *ni, int k, const uint8_t *name, uint16_t ver) {
    uint8_t *n = node_at(ni, k); memset(n, 0, NODE);
    uint32_t ip = VIP_BASE | (uint32_t)(k + 1); memcpy(n, &ip, 4);
    const uint8_t mac[6] = { 0x02, 0x5A, 0x41, 0x00, 0x00, (uint8_t)(k + 1) }; memcpy(n + 4, mac, 6);
    n[0xa] = (uint8_t)k; n[0xb] = 1; memcpy(n + 0xc, name, 0x20); memcpy(n + 0x2e, &ver, 2); memcpy(n + 0x30, &ver, 2);
}
static void set_state(int s) {   // (mu held)
    static const char *const nm[] = { "none", "initialized", "access point", "access point created", "station", "station connected", "error" };
    if (g_st != s) LOG("[ldn] state %s -> %s", nm[g_st], nm[s]);
    g_st = s; ldn_signal_event();
}

// ---------- the game's sockets on the virtual network (hle_net.c) ----------
enum { NFD = 4096, NOWN = 64, NPX = 64 };
static struct { uint16_t vport, lport; uint8_t on, down; } g_vs[NFD];
static int g_own[NOWN], g_nown; static uint16_t g_next_vport = 49152;
static struct { uint32_t vip; uint16_t vport, lport; int fd; } g_px[NPX]; static int g_npx;   // a remote (address, port) → its loopback sender
static int g_active;   // between Initialize and Finalize: the game's sockets aimed at 10.114.0.x are ours

static void own_add(int fd) { for (int i = 0; i < g_nown; i++) if (g_own[i] == fd) return; if (g_nown < NOWN) g_own[g_nown++] = fd; }
static void own_del(int fd) { for (int i = 0; i < g_nown; i++) if (g_own[i] == fd) { g_own[i] = g_own[--g_nown]; return; } }
static int px_for(uint32_t vip, uint16_t vport) {   // (mu held)
    for (int i = 0; i < g_npx; i++) if (g_px[i].vip == vip && g_px[i].vport == vport) return i;
    int i = g_npx < NPX ? g_npx++ : (int)((vip * 31u ^ vport) % NPX);
    if (g_px[i].fd > 0) close(g_px[i].fd);
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0); Addr a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) }; socklen_t l = sizeof a;
    bind(s, (struct sockaddr *)&a, sizeof a); getsockname(s, (struct sockaddr *)&a, &l);
    g_px[i].vip = vip; g_px[i].vport = vport; g_px[i].fd = s; g_px[i].lport = ntohs(a.sin_port); return i;
}
static void deliver(uint32_t src, uint16_t sport, uint16_t dport, const uint8_t *d, size_t n) {   // (mu held) to every game socket on that virtual port
    for (int i = 0; i < g_nown; i++) {
        int fd = g_own[i]; if (g_vs[fd].vport != dport || g_vs[fd].down) continue;
        int p = px_for(src, sport); Addr to = { .sin_family = AF_INET, .sin_port = htons(g_vs[fd].lport), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        sendto(g_px[p].fd, d, n, MSG_DONTWAIT | MSG_NOSIGNAL, (struct sockaddr *)&to, sizeof to);
    }
}
static void socks_down(void) {   // (mu held) the network is gone: the game's sockets on it fail from now on, a blocked receive wakes
    int n = 0; for (int i = 0; i < g_nown; i++) { int fd = g_own[i]; if (!g_vs[fd].down) { g_vs[fd].down = 1; shutdown(fd, SHUT_RD); n++; } }
    if (n) LOG("[ldn] the network is gone: %d socket(s) fail from now on", n);
}
static int vbind_locked(int fd, uint16_t vport) {   // the socket on the phone's loopback (any port), its virtual port remembered
    Addr lo = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) }; socklen_t l = sizeof lo;
    if (bind(fd, (struct sockaddr *)&lo, sizeof lo) || getsockname(fd, (struct sockaddr *)&lo, &l)) return -1;
    if (!vport) for (int tries = 0; tries < 16384 && !vport; tries++) {
        uint16_t p = g_next_vport++; if (g_next_vport < 49152) g_next_vport = 49152;
        int used = 0; for (int i = 0; i < g_nown; i++) if (g_vs[g_own[i]].vport == p) used = 1;
        if (!used) vport = p; }
    g_vs[fd].vport = vport; g_vs[fd].lport = ntohs(lo.sin_port); g_vs[fd].on = 1; g_vs[fd].down = 0; own_add(fd);
    return 0;
}
static int virt(uint32_t ip) { return (ip & 0xFFFFFF00u) == VIP_BASE || ip == 0xFFFFFFFFu; }
// bind: an address on the virtual network, or any address while local play is up (the game's session library binds its UDP port so) → ours; -2: not ours
int zald_bind(int fd, const struct sockaddr_in *a) {
    if (!g_active || fd < 0 || fd >= NFD) return -2;
    uint32_t ip = ntohl(a->sin_addr.s_addr); if (!virt(ip) && ip != 0) return -2;
    int type = 0; socklen_t l = sizeof type; if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &l) || type != SOCK_DGRAM) return -2;
    pthread_mutex_lock(&mu); int r = vbind_locked(fd, ntohs(a->sin_port)); pthread_mutex_unlock(&mu);
    if (!r) LOG("[ldn] game socket %d on the virtual network, port %u", fd, ntohs(a->sin_port));
    return r;
}
static void send_data(const Addr *to, const uint8_t *b, size_t n);
static void route(const uint8_t *b, size_t n, int from_node);
long zald_sendto(int fd, const void *buf, unsigned long n, const struct sockaddr_in *to) {
    if (!g_active || fd < 0 || fd >= NFD) return -2;
    uint32_t dst = ntohl(to->sin_addr.s_addr); if (!virt(dst)) return -2;
    if (n > 8 * FRAG_MAX - 12) { errno = EMSGSIZE; return -1; }
    pthread_mutex_lock(&mu);
    if (!g_vs[fd].on) {   // bound for real (before local play was up) or not at all: taken over, its port as the virtual one
        Addr me; socklen_t l = sizeof me;
        if (!getsockname(fd, (struct sockaddr *)&me, &l) && me.sin_port) { g_vs[fd].vport = g_vs[fd].lport = ntohs(me.sin_port); g_vs[fd].on = 1; g_vs[fd].down = 0; own_add(fd); }
        else if (vbind_locked(fd, 0)) { pthread_mutex_unlock(&mu); return -1; }
    }
    if (g_vs[fd].down) { pthread_mutex_unlock(&mu); errno = ENETDOWN; return -1; }
    static uint8_t body[12 + 8 * FRAG_MAX];
    uint16_t sp = g_vs[fd].vport, dp = ntohs(to->sin_port);
    memcpy(body, &g_vip, 4); memcpy(body + 4, &sp, 2); memcpy(body + 6, &dp, 2); memcpy(body + 8, &dst, 4); memcpy(body + 12, buf, n);
    if (dst == VIP_BCAST || dst == 0xFFFFFFFFu || dst == g_vip) deliver(g_vip, sp, dp, buf, n);   // (to ourselves too)
    if (dst != g_vip) { if (g_st == ST_CONNECTED) send_data(&g_host, body, 12 + n); else if (g_st == ST_AP_CREATED) route(body, 12 + n, 0); }
    pthread_mutex_unlock(&mu);
    return (long)n;
}
long zald_recvfrom(int fd, void *b, unsigned long n, int flags, struct sockaddr_in *from) {
    if (fd < 0 || fd >= NFD || !g_vs[fd].on) return -2;
    for (;;) {
        if (g_vs[fd].down) { errno = ENETDOWN; return -1; }
        Addr h; socklen_t l = sizeof h; long r = recvfrom(fd, b, n, flags, (struct sockaddr *)&h, &l);
        if (r < 0) return -1;
        if (g_vs[fd].down) { errno = ENETDOWN; return -1; }
        int found = 0;
        if (h.sin_addr.s_addr == htonl(INADDR_LOOPBACK)) {
            pthread_mutex_lock(&mu);
            for (int i = 0; i < g_npx; i++) if (g_px[i].lport == ntohs(h.sin_port)) { memset(from, 0, sizeof *from); from->sin_family = AF_INET; from->sin_addr.s_addr = htonl(g_px[i].vip); from->sin_port = htons(g_px[i].vport); found = 1; break; }
            pthread_mutex_unlock(&mu);
        }
        if (found) return r;
        if (flags & MSG_PEEK) { recv(fd, b, 0, 0); }   // (a stray datagram, not one of ours: dropped)
        if ((flags & MSG_DONTWAIT) || ((fcntl)(fd, F_GETFL) & O_NONBLOCK)) { errno = EAGAIN; return -1; }
    }
}
int zald_sockname(int fd, struct sockaddr_in *a) {
    if (fd < 0 || fd >= NFD || !g_vs[fd].on) return 0;
    memset(a, 0, sizeof *a); a->sin_family = AF_INET; a->sin_port = htons(g_vs[fd].vport); a->sin_addr.s_addr = htonl(g_vip ? g_vip : VIP_BASE | 1); return 1;
}
void zald_close(int fd) { if (fd < 0 || fd >= NFD || !g_vs[fd].on) return; pthread_mutex_lock(&mu); g_vs[fd].on = 0; own_del(fd); pthread_mutex_unlock(&mu); }

// ---------- the transport ----------
static void tp_send(const Addr *to, int type, int node, const void *body, size_t len) {
    uint8_t buf[sizeof(TpHdr) + 0x600]; if (g_tp < 0 || len > 0x600) return;
    TpHdr h = { TP_MAGIC, g_id, (uint8_t)type, (uint8_t)node, (uint16_t)len }; memcpy(buf, &h, sizeof h); if (len) memcpy(buf + sizeof h, body, len);
    sendto(g_tp, buf, sizeof h + len, MSG_DONTWAIT | MSG_NOSIGNAL, (const struct sockaddr *)to, sizeof *to);
}
static void tp_send2(const Addr *to, int type, int node) { tp_send(to, type, node, NULL, 0); tp_send(to, type, node, NULL, 0); }   // a last word (TP_LEAVE, TP_CLOSE): nobody asks for it again, so twice, against a lost packet
static void tp_send_all(int type, const void *body, size_t len) { for (int i = 0; i < g_ntgt; i++) tp_send(&g_tgt[i], type, 0, body, len); }
static void announce(void) {   // (mu held) the network to every target and to each member (a VPN friend need not be in our list to keep hearing its host)
    tp_send_all(TP_ADV, g_ni, NI_SIZE);
    for (int k = 1; k < MAXN; k++) if (node_on(g_ni, k)) tp_send(&g_member[k], TP_ADV, 0, g_ni, NI_SIZE);
}
static void send_netinfo(void) { for (int k = 1; k < MAXN; k++) if (node_on(g_ni, k)) tp_send(&g_member[k], TP_NETINFO, k, g_ni, NI_SIZE); }
static void send_data(const Addr *to, const uint8_t *b, size_t n) {
    g_stat.tx++;
    if (n <= FRAG_MAX) { tp_send(to, TP_DATA, 0, b, n); return; }
    static uint16_t id; id++; int count = (int)((n + FRAG_MAX - 1) / FRAG_MAX);
    for (int i = 0; i < count; i++) {
        uint8_t piece[4 + FRAG_MAX]; size_t off = (size_t)i * FRAG_MAX, len = n - off < FRAG_MAX ? n - off : FRAG_MAX;
        memcpy(piece, &id, 2); piece[2] = (uint8_t)i; piece[3] = (uint8_t)count; memcpy(piece + 4, b + off, len);
        tp_send(to, TP_FRAG, 0, piece, 4 + len); g_stat.frag_tx++;
    }
}
static struct { Addr from; uint16_t id; uint8_t count, got; size_t len[8]; uint8_t data[8 * FRAG_MAX]; uint64_t at; } g_re[16];   // (a host hears up to 7 players at once, their pieces mixed; at 0: free)
static size_t frag_add(const Addr *from, const uint8_t *p, size_t n, const uint8_t **out) {   // a piece → the whole message once every piece is in, else 0
    if (n < 4) return 0;
    uint16_t id; memcpy(&id, p, 2); int idx = p[2], count = p[3];
    if (count < 1 || count > 8 || idx >= count || n - 4 > FRAG_MAX) return 0;
    int slot = -1, old = 0;
    for (int i = 0; i < 16; i++) { if (g_re[i].at && g_re[i].id == id && same(&g_re[i].from, from)) slot = i; if (g_re[i].at < g_re[old].at) old = i; }
    if (slot < 0) { slot = old; g_re[slot].got = 0; memset(g_re[slot].len, 0, sizeof g_re[slot].len); g_re[slot].from = *from; g_re[slot].id = id; g_re[slot].count = (uint8_t)count; g_re[slot].at = now_ms(); }
    if (count != g_re[slot].count || (idx < count - 1 && n - 4 != FRAG_MAX)) return 0;
    g_re[slot].at = now_ms(); memcpy(g_re[slot].data + (size_t)idx * FRAG_MAX, p + 4, n - 4); g_re[slot].len[idx] = n - 4; g_re[slot].got |= (uint8_t)(1u << idx); g_stat.frag_rx++;
    if (g_re[slot].got != (uint8_t)((1u << count) - 1)) return 0;
    size_t total = (size_t)(count - 1) * FRAG_MAX + g_re[slot].len[count - 1]; g_re[slot].at = 0; *out = g_re[slot].data; return total;
}
static void route(const uint8_t *b, size_t n, int from_node) {   // (mu held) a game datagram: delivered here, and passed on by the host
    if (n < 12) return;
    uint32_t src, dst; uint16_t sp, dp; memcpy(&src, b, 4); memcpy(&sp, b + 4, 2); memcpy(&dp, b + 6, 2); memcpy(&dst, b + 8, 4);
    int bc = dst == VIP_BCAST || dst == 0xFFFFFFFFu;
    if (bc || dst == g_vip) deliver(src, sp, dp, b + 12, n - 12);
    if (g_st != ST_AP_CREATED) return;
    for (int k = 1; k < MAXN; k++) if (k != from_node && node_on(g_ni, k) && (bc || dst == (VIP_BASE | (uint32_t)(k + 1)))) send_data(&g_member[k], b, n);
}
static void tp_recv(const uint8_t *buf, int n, const Addr *from) {
    TpHdr h; if (n < (int)sizeof h) return; memcpy(&h, buf, sizeof h);
    if (h.magic != TP_MAGIC || h.from == g_id || (int)(sizeof h + h.len) > n) return;
    const uint8_t *b = buf + sizeof h;
    pthread_mutex_lock(&mu);
    static uint8_t info[NI_SIZE]; if (h.len == NI_SIZE && (h.type == TP_ADV || h.type == TP_ACCEPT || h.type == TP_NETINFO)) { memcpy(info, b, NI_SIZE); ldn_info_clean(info); b = info; }   // (mu held)
    // signs of life: only what a phone in this session sends. One that left (its "I left" lost) and searches on, or hosts something new, would otherwise count as here for ever
    int data = h.type == TP_DATA || h.type == TP_FRAG || h.type == TP_ALIVE;
    if (g_st == ST_CONNECTED && same(from, &g_host) && (data || h.type == TP_NETINFO || (h.type == TP_ADV && h.len == NI_SIZE && !memcmp(b + 0x10, g_ni + 0x10, 0x10)))) g_host_heard = now_ms();
    if (data && g_st == ST_AP_CREATED) for (int k = 1; k < MAXN; k++) if (node_on(g_ni, k) && same(&g_member[k], from)) g_heard_at[k] = now_ms();
    // someone still plays in a session of ours that is over for it (our "closed" lost, a new one opened, or it was gone too long): told so again. Versions up to 1.2.1 stayed
    //   in the old session for ever, as whatever we send counted as a sign of life there
    if (data && !(g_st == ST_CONNECTED && same(from, &g_host))) {
        int member = 0; if (g_st == ST_AP_CREATED) for (int k = 1; k < MAXN; k++) member |= node_on(g_ni, k) && same(&g_member[k], from);
        static uint64_t told; if (!member && now_ms() - told >= 50) { told = now_ms(); tp_send(from, TP_CLOSE, 0, NULL, 0); } }
    switch (h.type) {
    case TP_ADV: {
        if (h.len != NI_SIZE) break;
        int slot = 0;
        for (int i = 0; i < 8; i++) if (g_heard[i].at && same(&g_heard[i].from, from) && memcmp(g_heard[i].ni + 0x10, b + 0x10, 0x10)) g_heard[i].at = 0;   // (a phone hosts one network at a time: its earlier one is over, no longer offered)
        for (int i = 0; i < 8; i++) { if (!memcmp(g_heard[i].ni + 0x10, b + 0x10, 0x10)) { slot = i; break; } if (g_heard[i].at < g_heard[slot].at) slot = i; }
        // a network we know is taken from where we hear it: the same one from another address counts only once the first has gone silent (else whoever repeats a host's
        //   announcement gets its players). Straight on the Wi-Fi goes before the way through an online room. Another game's network never pushes out one of ours
        uint64_t quiet = now_ms() - g_heard[slot].at; int known = g_heard[slot].at && !memcmp(g_heard[slot].ni + 0x10, b + 0x10, 0x10), room = by_room(&g_heard[slot].from);
        int keep = known ? !same(&g_heard[slot].from, from) && quiet <= (room ? ROOM_HEARD_MS : HEARD_MS) && !(room && !by_room(from))
            : g_comm && g_heard[slot].at && quiet <= HEARD_MS && memcmp(b, &g_comm, 8) && !memcmp(g_heard[slot].ni, &g_comm, 8);
        if (!keep && !known) LOG("[ldn] heard a network from %s (%u/%u players)", astr(from), b[LDN + 0x17], b[LDN + 0x16]);
        if (!keep) { memcpy(g_heard[slot].ni, b, NI_SIZE); g_heard[slot].from = *from; g_heard[slot].at = now_ms(); }
        // our host's own announcement carries its player list: taken when it differs, as the TP_NETINFO that said so may have been lost (a third or fourth raider
        //   the others never saw). A list without us for 3 s: the host dropped us and its word of it was lost
        if (g_st == ST_CONNECTED && same(from, &g_host) && !memcmp(b + 0x10, g_ni + 0x10, 0x10)) {
            uint32_t ip; memcpy(&ip, b + NODES + NODE * g_node, 4); int us = node_on(b, g_node) && ip == g_vip && !memcmp(b + NODES + NODE * g_node + 0xc, node_at(g_ni, g_node) + 0xc, 0x20);
            if (us) { g_missing = 0; if (memcmp(g_ni, b, NI_SIZE)) { memcpy(g_ni, b, NI_SIZE); ldn_signal_event(); } }
            else if (!g_missing) g_missing = now_ms();
            else if (now_ms() - g_missing > 3000) { LOG("[ldn] the host's list no longer has this player: the network is lost"); g_reason = 6; socks_down(); g_node = -1; set_state(ST_STATION); } }
        break; }
    case TP_ALIVE:
        if (g_st == ST_CONNECTED && same(from, &g_host) && h.len >= 8) { memcpy(&g_mods_of[0], b, 8); g_mods_known[0] = 1; }
        if (g_st != ST_AP_CREATED) break;
        for (int k = 1; k < MAXN; k++) if (node_on(g_ni, k) && same(&g_member[k], from)) { g_beats[k] = 1; if (h.len >= 8) { memcpy(&g_mods_of[k], b, 8); g_mods_known[k] = 1; } }
        break;
    case TP_PROBE: {   // (12 bytes in, 1164 out: each asker at most 10 times a second, 64 answers a second in all, so nobody can aim us at someone else)
        static struct { Addr a; uint64_t at; } asked[8]; static int next, n; static uint64_t sec; uint64_t t = now_ms(); if (g_st != ST_AP_CREATED) break;
        if (t - sec >= 1000) sec = t, n = 0;
        int k = -1; for (int i = 0; i < 8; i++) if (asked[i].at && same(&asked[i].a, from)) k = i;
        if (n >= 64 || (k >= 0 && t - asked[k].at < 100)) break;
        if (k < 0) { k = next; next = (next + 1) % 8; asked[k].a = *from; }
        asked[k].at = t; n++; tp_send(from, TP_ADV, 0, g_ni, NI_SIZE); break; }
    case TP_CONNECT: {
        if (h.len < 0x32 || g_st != ST_AP_CREATED || memcmp(b, g_ni + 0x10, 0x10)) { tp_send(from, TP_REFUSE, 0, NULL, 0); break; }
        uint16_t pl = 0; if (h.len >= 0x32 + sizeof g_pass) memcpy(&pl, b + 0x32, 2);
        if (pl) {   // (one of ours sends the game's passphrase, checked as the Switch does; a ZA Recomp station sends none)
            uint16_t hl; memcpy(&hl, g_pass, 2);
            if (pl != hl || memcmp(b + 0x34, g_pass + 2, pl < 0x40 ? pl : 0x40)) { LOG("[ldn] refused a player (another passphrase: another game version?)"); tp_send(from, TP_REFUSE, 0, NULL, 0); break; }
        }
        { int away = 0; for (int i = 0; i < 8; i++) if (g_sent_away[i].until > now_ms() && same_player(&g_sent_away[i].a, from)) away = 1;
          if (away) { tp_send(from, TP_REFUSE, 0, NULL, 0); break; } }
        int id = -1;
        for (int k = 1; k < MAXN && id < 0; k++) if (node_on(g_ni, k) && same(&g_member[k], from)) id = k;   // (the same game asking again: its node)
        // the same question again before our answer got there (a slow connection: asked every half second): answered again, nothing new for the game
        if (id > 0 && g_member_id[id] == h.from && now_ms() - g_joined_at[id] < 4000 && !memcmp(node_at(g_ni, id) + 0xc, b + 0x10, 0x20)) { tp_send(from, TP_ACCEPT, id, g_ni, NI_SIZE); break; }
        for (int k = 1; k < g_ni[LDN + 0x16] && k < MAXN && id < 0; k++) if (!node_on(g_ni, k)) id = k;
        if (id < 0 || g_ni[LDN + 0x12] == 1) { LOG("[ldn] refused a player (%s)", id < 0 ? "the network is full" : "accept policy"); tp_send(from, TP_REFUSE, 0, NULL, 0); break; }
        uint16_t ver; memcpy(&ver, b + 0x30, 2);
        node_fill(g_ni, id, b + 0x10, ver); recount(g_ni); g_member[id] = *from; g_heard_at[id] = g_joined_at[id] = now_ms(); g_member_id[id] = h.from; g_beats[id] = 0; g_mods_known[id] = 0;
        LOG("[ldn] player \"%.32s\" joined as node %d (%s)", (const char *)(b + 0x10), id, astr(from));
        tp_send(from, TP_ACCEPT, id, g_ni, NI_SIZE); send_netinfo(); ldn_signal_event();
        break; }
    case TP_ACCEPT: case TP_REFUSE:
        // let in, but we no longer wait for it (the answer took too long, or the player went back): said so at once, else the host keeps an empty seat for us
        if (h.type == TP_ACCEPT && !g_joining && !(g_st == ST_CONNECTED && same(from, &g_host))) { tp_send2(from, TP_LEAVE, h.node); break; }
        if (g_st != ST_STATION || g_answer || !same(from, &g_host)) break;
        if (h.type == TP_ACCEPT && h.len == NI_SIZE && h.node >= 1 && h.node < MAXN) { memcpy(g_ni, b, NI_SIZE); g_node = h.node; g_vip = VIP_BASE | (uint32_t)(h.node + 1); g_answer = 1; }
        else g_answer = -1;
        pthread_cond_broadcast(&cv);
        break;
    case TP_NETINFO:
        if (g_st != ST_CONNECTED || h.len != NI_SIZE || !same(from, &g_host)) break;
        if (memcmp(g_ni, b, NI_SIZE)) { memcpy(g_ni, b, NI_SIZE); ldn_signal_event(); }
        break;
    case TP_LEAVE:
        if (g_st != ST_AP_CREATED || h.node < 1 || h.node >= MAXN || !node_on(g_ni, h.node) || !same(from, &g_member[h.node])) break;
        LOG("[ldn] node %d left", h.node); memset(node_at(g_ni, h.node), 0, NODE); recount(g_ni); send_netinfo(); ldn_signal_event();
        break;
    case TP_CLOSE:
        for (int i = 0; i < 8; i++) if (same(&g_heard[i].from, from)) g_heard[i].at = 0;
        if (g_st != ST_CONNECTED || !same(from, &g_host)) break;
        LOG("[ldn] the host closed the network"); g_reason = 3; socks_down(); g_node = -1; set_state(ST_STATION);
        break;
    case TP_DATA: case TP_FRAG: {
        if (g_st != ST_AP_CREATED && g_st != ST_CONNECTED) break;
        const uint8_t *m = b; size_t len = h.len;
        int fn = 0; if (g_st == ST_AP_CREATED) for (int k = 1; k < MAXN; k++) if (node_on(g_ni, k) && same(&g_member[k], from)) fn = k;
        if (g_st == ST_AP_CREATED ? !fn : !same(from, &g_host)) { g_stat.bad++; break; }   // (before the pieces are put together: a stranger's would push out the players' own)
        if (h.type == TP_FRAG && !(len = frag_add(from, b, h.len, &m))) break;
        uint32_t src = 0; if (len >= 12) memcpy(&src, m, 4);
        // a host takes data from its stations only, each with its own address as the sender; a station from its host only (who passes on the others')
        if (g_st == ST_AP_CREATED && (!fn || len < 12 || src != (VIP_BASE | (uint32_t)(fn + 1)))) { g_stat.bad++; break; }
        if (g_st == ST_CONNECTED && !same(from, &g_host)) { g_stat.bad++; break; }
        g_stat.rx++; route(m, len, fn);
        break; }
    }
    pthread_mutex_unlock(&mu);
}
static void *tp_main(void *arg) {
    (void)arg; static uint8_t buf[0x800]; uint64_t last_adv = 0, last_alive = 0, rate_t = 0, last_stat = 0, logged = 0; int rate_n = 0;
    for (;;) {
        struct pollfd pf = { g_tp, POLLIN, 0 };
        if (poll(&pf, 1, 50) > 0) {
            Addr from; socklen_t fl = sizeof from; int n = (int)recvfrom(g_tp, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
            uint64_t t = now_ms(); if (t - rate_t >= 1000) rate_t = t, rate_n = 0;
            if (n > 0 && ++rate_n > 4000) { if (rate_n == 4001) LOG("[ldn] over 4000 packets this second: the rest dropped"); n = 0; }   // (a flood never reaches the game)
            if (n > 0) tp_recv(buf, n, &from);
        }
        uint64_t t = now_ms();
        if (t - last_adv < 200) continue;
        last_adv = t;
        pthread_mutex_lock(&mu);
        if (g_st == ST_AP_CREATED) announce();
        if ((g_st == ST_CONNECTED || g_st == ST_AP_CREATED) && t - last_alive >= ALIVE_MS) { last_alive = t; if (g_st == ST_CONNECTED) tp_send(&g_host, TP_ALIVE, g_node, &g_mods, 8);
            else for (int k = 1; k < MAXN; k++) if (node_on(g_ni, k)) tp_send(&g_member[k], TP_ALIVE, 0, &g_mods, 8); }
        if (g_st == ST_AP_CREATED) { int gone = 0;
            for (int k = 1; k < MAXN; k++) if (node_on(g_ni, k) && t - g_heard_at[k] > (g_beats[k] ? silence(&g_member[k]) : g_heard_at[k] == g_joined_at[k] ? MUTE_MS : QUIET_MS)) {
                LOG("[ldn] nothing from node %d for %llu ms: it is gone", k, (unsigned long long)(t - g_heard_at[k])); memset(node_at(g_ni, k), 0, NODE); g_beats[k] = 0; gone = 1; }
            if (gone) { recount(g_ni); send_netinfo(); ldn_signal_event(); } }
        if (g_st == ST_CONNECTED && t - g_host_heard > silence(&g_host)) {   // the host silent for 5 s (15 s in an online room): lost (the Switch says "signal lost"; the game would wait forever otherwise)
            LOG("[ldn] nothing from the host for %llu ms: the network is lost", (unsigned long long)(t - g_host_heard));
            g_reason = 6; socks_down(); g_node = -1; set_state(ST_STATION);
        }
        if (t - last_stat >= 5000 && g_stat.tx + g_stat.rx != logged) { last_stat = t; logged = g_stat.tx + g_stat.rx;
            LOG("[ldn] game data: sent %llu (%llu pieces), got %llu (%llu pieces), %llu dropped", (unsigned long long)g_stat.tx, (unsigned long long)g_stat.frag_tx,
                (unsigned long long)g_stat.rx, (unsigned long long)g_stat.frag_rx, (unsigned long long)g_stat.bad); }
        pthread_mutex_unlock(&mu);
    }
    return NULL;
}
static void add_tgt(uint32_t ip_be, uint16_t port) {
    for (int i = 0; i < g_ntgt; i++) if (g_tgt[i].sin_addr.s_addr == ip_be && g_tgt[i].sin_port == htons(port)) return;
    if (g_ntgt >= (int)(sizeof g_tgt / sizeof *g_tgt)) return;
    Addr *a = &g_tgt[g_ntgt++]; memset(a, 0, sizeof *a); a->sin_family = AF_INET; a->sin_addr.s_addr = ip_be; a->sin_port = htons(port);
}
// the Wi-Fi networks' broadcast addresses (wlan*, the phone's own hotspot swlan* / ap* / softap*, wired eth*): never mobile data (rmnet*, ccmni*), where no other
//   player can be (#211: local play hosting over mobile data all the time). DM_LDN_ANY_IF=1: any interface's
static int lan_targets(void) {
    struct ifaddrs *ia, *i; if (getifaddrs(&ia)) return 0; int n = 0; const char *any = getenv("DM_LDN_ANY_IF");
    static const char *const pref[] = { "wlan", "swlan", "ap", "softap", "eth" };
    for (i = ia; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
        int ok = any && atoi(any) > 0; for (unsigned p = 0; p < sizeof pref / sizeof *pref && !ok; p++) ok = !strncmp(i->ifa_name, pref[p], strlen(pref[p]));
        if (!ok) continue;
        uint32_t ip = ntohl(((Addr *)i->ifa_addr)->sin_addr.s_addr), mask = i->ifa_netmask ? ntohl(((Addr *)i->ifa_netmask)->sin_addr.s_addr) : 0xFFFFFF00u;
        for (int p = 0; p < 8; p++) add_tgt(htonl((ip & mask) | ~mask), (uint16_t)(TP_PORT + p));
        struct in_addr a = { htonl(ip) }; LOG("[ldn] on %s: %s", i->ifa_name, inet_ntoa(a)); n++;
    }
    freeifaddrs(ia); return n;
}
static int peer_targets(void) {   // DM_LDN_PEERS: the friends' addresses (a VPN: Tailscale's 100.x, ZeroTier, ...), "ip[:port]" separated by commas or spaces
    const char *p = g_peers_set ? g_peers : getenv("DM_LDN_PEERS"); int n = 0;
    while (p && *p) {
        while (*p == ',' || *p == ' ' || *p == ';' || *p == '\n') p++;
        if (!*p) break;
        char host[64] = {0}; int k = 0; while (*p && *p != ',' && *p != ' ' && *p != ';' && *p != ':' && k < 63) host[k++] = *p++;
        int port = TP_PORT; if (*p == ':') port = (int)strtol(p + 1, (char **)&p, 10);
        while (*p && *p != ',' && *p != ' ' && *p != ';') p++;
        struct in_addr a; if (!inet_pton(AF_INET, host, &a) || port <= 0 || port > 65535) { LOG("[ldn] friend's address \"%s\" is not an IPv4 address: skipped", host); continue; }
        for (int i = 0; i < (port == TP_PORT ? 8 : 1); i++) add_tgt(a.s_addr, (uint16_t)(port + i));
        LOG("[ldn] friend %s:%d", host, port); n++;
    }
    return n;
}
static int tp_start(void) {   // (mu held) once per run: the socket and its thread stay (Initialize / Finalize come and go while the game hosts and searches)
    if (g_tp >= 0) return 1;
    unsigned seed = (unsigned)now_ms() ^ (unsigned)getpid() << 16; int fr = open("/dev/urandom", O_RDONLY | O_CLOEXEC); if (fr >= 0) { if (read(fr, &g_id, 4) != 4) g_id = 0; close(fr); }
    if (!g_id) g_id = seed * 2654435761u | 1;
    for (int i = 0; i < 8; i++) {
        int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0); if (s < 0) break;
        Addr a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)(TP_PORT + i)), .sin_addr.s_addr = htonl(INADDR_ANY) };
        if (!bind(s, (struct sockaddr *)&a, sizeof a)) { int on = 1; setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof on); g_tp = s; g_port = (uint16_t)(TP_PORT + i); break; }
        close(s);
    }
    if (g_tp < 0) { LOG("[RED] [ldn] no free local play port (UDP %d..%d): local play is off", TP_PORT, TP_PORT + 7); return 0; }
    for (int i = 0; i < 8; i++) if (TP_PORT + i != g_port) add_tgt(htonl(INADDR_LOOPBACK), (uint16_t)(TP_PORT + i));   // (other copies on this phone)
    pthread_t t; if (pthread_create(&t, NULL, tp_main, NULL)) { close(g_tp); g_tp = -1; return 0; }
    pthread_detach(t);
    LOG("[ldn] local play on UDP %u (ZA Recomp's protocol, id %08x)", g_port, g_id);
    return 1;
}

// ---------- nn::ldn (hle_ldn.c calls these while this protocol is chosen) ----------
int zald_wanted(void) { const char *p = getenv("DM_LDN_PROTO"); return !(p && !strcmp(p, "old")); }
int zald_init(void) {   // 0 ok
    pthread_mutex_lock(&mu);
    g_ntgt = 0; int lan = lan_targets(), peers = peer_targets();
    const char *lo = getenv("DM_LDN_LOOPBACK");   // (tests: two copies on one phone, no Wi-Fi)
    if (!lan && !peers && !(lo && atoi(lo) > 0)) { static int said; if (!said++) LOG("[ldn] no Wi-Fi network and no friend's address: local play needs the phone on Wi-Fi, or a friend's VPN address (mobile data is not used for it)"); pthread_mutex_unlock(&mu); return -2; }   // (-2: nobody to reach)
    if (!tp_start()) { pthread_mutex_unlock(&mu); return -1; }
    for (int i = 0; i < 8; i++) if (TP_PORT + i != g_port) add_tgt(htonl(INADDR_LOOPBACK), (uint16_t)(TP_PORT + i));
    g_lan = lan; g_active = 1; g_reason = 0; g_node = -1; g_vip = 0; set_state(ST_INIT);
    LOG("[ldn] local play ready: %d network(s), %d friend(s), %d announce targets", lan, peers, g_ntgt);
    pthread_mutex_unlock(&mu); return 0;
}
void dm_ldn_set_peers(const char *p) {   // the friends' addresses changed while playing (the menu; an online room's bridge): at once, no restart
    pthread_mutex_lock(&mu); snprintf(g_peers, sizeof g_peers, "%s", p ? p : ""); g_peers_set = 1;
    if (g_active) { g_ntgt = 0; lan_targets(); peer_targets(); for (int i = 0; i < 8; i++) if (TP_PORT + i != g_port) add_tgt(htonl(INADDR_LOOPBACK), (uint16_t)(TP_PORT + i)); }
    pthread_mutex_unlock(&mu); }
// ---------- for the menu's Play together page (GameMenu.java, Together.java) ----------
// what others typed as their name: no control characters (the lines' own tab and newline among them); at most 32 bytes, a character cut off at the end dropped
static void clean_name(char out[33], const uint8_t *in) {
    int n = 0; while (n < 32 && in[n]) { out[n] = in[n] < 0x20 || in[n] == 0x7f ? ' ' : (char)in[n]; n++; }
    int c = n; while (c > 0 && ((uint8_t)out[c - 1] & 0xC0) == 0x80) c--;
    if (c > 0 && (uint8_t)out[c - 1] >= 0xC0) { uint8_t l = (uint8_t)out[c - 1]; int need = l >= 0xF0 ? 4 : l >= 0xE0 ? 3 : 2; if (n - (c - 1) < need) n = c - 1; } else if (c == 0) n = 0;
    out[n] = 0; }
// The session as lines: "role host|member", "players n max", "mods <hex>" (ours), "node <k> <1: us> <mods hex, - not known> <name>" for each player, the host first;
//   and "near <players> <max> <1: through the online room> <name>" for each game around that is not this one. Fields are separated by tabs. "" while local play is not running
size_t dm_ldn_room(char *out, size_t cap) {
    if (!cap) return 0; size_t n = 0; out[0] = 0; char nm[33];
#define ADDL(...) do { int w_ = snprintf(out + n, cap - n, __VA_ARGS__); if (w_ < 0 || (size_t)w_ >= cap - n) { out[n] = 0; goto done; } n += (size_t)w_; } while (0)
    pthread_mutex_lock(&mu); uint64_t t = now_ms(); if (!g_active) goto done;
    int in = g_st == ST_AP_CREATED || g_st == ST_CONNECTED;
    if (in) { ADDL("role\t%s\nplayers\t%d\t%d\nmods\t%016llx\n", g_st == ST_AP_CREATED ? "host" : "member", g_ni[LDN + 0x17], g_ni[LDN + 0x16], (unsigned long long)g_mods);
        for (int k = 0; k < MAXN; k++) if (node_on(g_ni, k)) { clean_name(nm, node_at(g_ni, k) + 0xc); int us = k == g_node; char md[20] = "-";
            if (us || g_mods_known[k]) snprintf(md, sizeof md, "%016llx", (unsigned long long)(us ? g_mods : g_mods_of[k])); ADDL("node\t%d\t%d\t%s\t%s\n", k, us, md, nm); } }
    for (int i = 0; i < 8; i++) { const uint8_t *h = g_heard[i].ni; if (!g_heard[i].at || t - g_heard[i].at > 3000 || (g_comm && memcmp(h, &g_comm, 8)) || (in && !memcmp(h + 0x10, g_ni + 0x10, 16))) continue;
        clean_name(nm, h + NODES + 0xc); ADDL("near\t%u\t%u\t%d\t%s\n", h[LDN + 0x17], h[LDN + 0x16], by_room(&g_heard[i].from), nm); }
done: pthread_mutex_unlock(&mu); return n;
#undef ADDL
}
int dm_ldn_kick(int k) {   // the host removes a player: 1 done
    int ok = 0; pthread_mutex_lock(&mu);
    if (g_st == ST_AP_CREATED && k >= 1 && k < MAXN && node_on(g_ni, k)) { int s = 0; for (int i = 0; i < 8; i++) if (g_sent_away[i].until < g_sent_away[s].until) s = i;
        g_sent_away[s].a = g_member[k]; g_sent_away[s].until = now_ms() + 60000; tp_send2(&g_member[k], TP_CLOSE, k); LOG("[ldn] node %d removed by the player", k);
        memset(node_at(g_ni, k), 0, NODE); recount(g_ni); send_netinfo(); ldn_signal_event(); ok = 1; }
    pthread_mutex_unlock(&mu); return ok; }
void dm_ldn_set_mods(const char *hex) { pthread_mutex_lock(&mu); g_mods = hex ? strtoull(hex, NULL, 16) : 0; pthread_mutex_unlock(&mu); }
int zald_others(void) { int s = g_st; return (s == ST_AP_CREATED || s == ST_CONNECTED) && g_ni[LDN + 0x17] > 1; }   // (someone else in the session)
static void leave_locked(void) {   // a station leaves / the host closes its network
    if (g_st == ST_CONNECTED) tp_send2(&g_host, TP_LEAVE, g_node);
    if (g_st == ST_AP_CREATED) for (int k = 1; k < MAXN; k++) if (node_on(g_ni, k)) tp_send2(&g_member[k], TP_CLOSE, k);
}
void zald_fini(void) { pthread_mutex_lock(&mu); leave_locked(); g_active = 0; g_node = -1; set_state(ST_NONE); pthread_mutex_unlock(&mu); }
int zald_state(void) { return g_st; }
int zald_reason(void) { return g_reason; }
int zald_in_session(void) { int s = g_st; return s == ST_AP || s == ST_AP_CREATED || s == ST_STATION || s == ST_CONNECTED; }
#define LOCKED(cond_ok, ...) do { pthread_mutex_lock(&mu); if (!(cond_ok)) { pthread_mutex_unlock(&mu); return RES_FAIL; } __VA_ARGS__; pthread_mutex_unlock(&mu); return RES_OK; } while (0)
Result zald_open_ap(void) { LOCKED(g_st == ST_INIT || g_st == ST_AP, set_state(ST_AP)); }
Result zald_close_ap(void) { LOCKED(1, { if (g_st == ST_AP_CREATED) leave_locked(); set_state(ST_INIT); }); }
Result zald_create(const uint8_t *nc, const uint8_t *sc, const uint8_t *uc) {
    pthread_mutex_lock(&mu);
    if (g_st != ST_AP) { pthread_mutex_unlock(&mu); return RES_FAIL; }
    uint16_t advn; memcpy(&advn, g_ni + ADVSIZE, 2); uint8_t adv[0x180]; memcpy(adv, g_ni + ADV, sizeof adv);   // (advertise data set before the network: kept)
    memset(g_ni, 0, NI_SIZE); memcpy(g_ni, nc, 0x10); memcpy(&g_comm, nc, 8);                                                    // IntentId
    int fr = open("/dev/urandom", O_RDONLY | O_CLOEXEC); uint8_t rnd[32] = {0}; if (fr >= 0) { if (read(fr, rnd, 32) != 32) memset(rnd, 0, 32); close(fr); }
    for (int i = 0; i < 32; i++) if (!rnd[i]) rnd[i] = (uint8_t)(now_ms() * 131u + (unsigned)i * 7u + g_id);
    memcpy(g_ni + 0x10, rnd, 16); memcpy(g_ni + LDN, rnd + 16, 16);                                       // SessionId, ServerRandom
    const uint8_t mac[6] = { 0x02, 0x5A, 0x41, 0x00, 0x00, 0x01 }; memcpy(g_ni + 0x20, mac, 6);           // Bssid
    g_ni[0x26] = 32; for (int i = 0; i < 32; i++) g_ni[0x27 + i] = "0123456789abcdef"[(rnd[i % 16] >> (i & 4)) & 15];
    int16_t ch; memcpy(&ch, nc + 0x10, 2); if (ch <= 0) ch = 6; memcpy(g_ni + 0x48, &ch, 2); g_ni[0x4a] = 3; g_ni[0x4b] = 2;   // channel, link level, LDN network
    memcpy(g_ni + LDN + 0x10, sc, 2);                                                                  // security mode
    g_ni[LDN + 0x16] = nc[0x12] && nc[0x12] <= MAXN ? nc[0x12] : MAXN;                                  // node count max
    memcpy(g_ni + ADVSIZE, &advn, 2); memcpy(g_ni + ADV, adv, sizeof adv);
    uint16_t ver; memcpy(&ver, nc + 0x14, 2); node_fill(g_ni, 0, uc, ver); recount(g_ni);
    memcpy(g_pass, sc + 2, sizeof g_pass);
    g_node = 0; g_vip = VIP_BASE | 1; g_reason = 0;
    LOG("[ldn] hosting: up to %d players, advertise data %u bytes", g_ni[LDN + 0x16], advn);
    set_state(ST_AP_CREATED); announce();
    pthread_mutex_unlock(&mu); return RES_OK;
}
Result zald_destroy(void) { LOCKED(g_st == ST_AP_CREATED, { leave_locked(); g_reason = 3; set_state(ST_AP); }); }
Result zald_adv(const void *d, uint64_t n) {
    if (n > 0x180) return RES_FAIL;
    LOCKED(1, { uint16_t s = (uint16_t)n; memcpy(g_ni + ADVSIZE, &s, 2); memset(g_ni + ADV, 0, 0x180); if (n) memcpy(g_ni + ADV, d, n); if (g_st == ST_AP_CREATED) { send_netinfo(); announce(); } });
}
Result zald_policy(int p) { LOCKED(1, g_ni[LDN + 0x12] = (uint8_t)p); }
Result zald_reject(uint32_t ip) {
    LOCKED(1, { for (int k = 1; k < MAXN; k++) if (node_on(g_ni, k) && (VIP_BASE | (uint32_t)(k + 1)) == ip) {
        tp_send2(&g_member[k], TP_CLOSE, k); memset(node_at(g_ni, k), 0, NODE); recount(g_ni); LOG("[ldn] node %d sent away", k); send_netinfo(); ldn_signal_event(); } });
}
Result zald_open_sta(void) { LOCKED(g_st == ST_INIT || g_st == ST_STATION, set_state(ST_STATION)); }
Result zald_close_sta(void) { LOCKED(1, { if (g_st == ST_CONNECTED) leave_locked(); g_node = -1; set_state(ST_INIT); }); }
// ScanFilter 0x60: NetworkId 0x20, NetworkType +0x20, Bssid +0x24, Ssid +0x2a, Flag +0x5c (1 LocalCommunicationId, 2 SessionId, 4 NetworkType, 8 Bssid, 16 Ssid,
//   32 SceneId, 64 IntentId, 128 NetworkId)
static int passes(const uint8_t *ni, const uint8_t *f) {
    uint32_t fl; memcpy(&fl, f + 0x5c, 4);
    if ((fl & (1 | 64 | 128)) && memcmp(ni, f, 8)) return 0;
    if ((fl & (32 | 64 | 128)) && memcmp(ni + 0xa, f + 0xa, 2)) return 0;
    if ((fl & (2 | 128)) && memcmp(ni + 0x10, f + 0x10, 16)) return 0;
    if ((fl & 16) && memcmp(ni + 0x26, f + 0x2a, 0x22)) return 0;
    return 1;
}
Result zald_scan(uint8_t *out, int *count, int max, const uint8_t *filter) {
    if (count) *count = 0;
    pthread_mutex_lock(&mu);
    // a host may scan too (nn::ldn takes a Scan in the access-point-created state: Sword / Shield look for other hosts while hosting)
    if (g_st != ST_STATION && g_st != ST_AP && g_st != ST_AP_CREATED) { pthread_mutex_unlock(&mu); return RES_FAIL; }
    if (filter) { uint32_t fl; memcpy(&fl, filter + 0x5c, 4); if (fl & (1 | 64 | 128)) memcpy(&g_comm, filter, 8); }
    tp_send_all(TP_PROBE, NULL, 0);   // every host answers now ("Nearby Players" may scan once, before an announcement could arrive)
    pthread_mutex_unlock(&mu);
    struct timespec ts = { 0, 300 * 1000000L }; nanosleep(&ts, NULL);
    pthread_mutex_lock(&mu);
    int n = 0; uint64_t t = now_ms();
    for (int i = 0; i < 8 && n < max && out; i++) {
        if (!g_heard[i].at || t - g_heard[i].at > (by_room(&g_heard[i].from) ? ROOM_HEARD_MS : HEARD_MS) || (filter && !passes(g_heard[i].ni, filter))) continue;
        if (g_st == ST_AP_CREATED && !memcmp(g_heard[i].ni + 0x10, g_ni + 0x10, 16)) continue;
        memcpy(out + (size_t)n * NI_SIZE, g_heard[i].ni, NI_SIZE); n++;
    }
    pthread_mutex_unlock(&mu);
    static int last = -1; if (n != last) LOG("[ldn] scan: %d network%s", n, n == 1 ? "" : "s"); last = n;
    if (count) *count = n;
    return RES_OK;
}
Result zald_connect(const uint8_t *want, const uint8_t *sc, const uint8_t *uc, int ver) {
    pthread_mutex_lock(&mu);
    if (g_st != ST_STATION) { pthread_mutex_unlock(&mu); return RES_FAIL; }
    int found = -1; for (int i = 0; i < 8; i++) if (g_heard[i].at && !memcmp(g_heard[i].ni + 0x10, want + 0x10, 16)) found = i;
    if (found < 0) { LOG("[ldn] join: that network isn't around any more"); pthread_mutex_unlock(&mu); return RES_FAIL; }
    uint8_t body[0x32 + 2 + 0x40] = {0}; memcpy(body, want + 0x10, 16); memcpy(body + 0x10, uc, 0x20); uint16_t v = (uint16_t)ver; memcpy(body + 0x30, &v, 2); memcpy(body + 0x32, sc + 2, 2 + 0x40);
    g_answer = 0; g_joining = 1; g_host = g_heard[found].from;
    for (int tries = 0; tries < 6 && !g_answer; tries++) {
        tp_send(&g_host, TP_CONNECT, 0, body, sizeof body);
        struct timespec until; clock_gettime(CLOCK_REALTIME, &until); until.tv_nsec += 500 * 1000000L; if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
        while (!g_answer && pthread_cond_timedwait(&cv, &mu, &until) == 0) {}
    }
    g_joining = 0;
    if (g_answer != 1) { if (g_answer) g_heard[found].at = 0;   /* (refused: not shown again until it announces itself) */ LOG("[ldn] join %s: %s", astr(&g_host), g_answer ? "refused by the host" : "no answer from the host"); pthread_mutex_unlock(&mu); return RES_FAIL; }
    g_reason = 0; g_host_heard = now_ms(); g_missing = 0; memset(g_mods_known, 0, sizeof g_mods_known);
    LOG("[ldn] joined %s as node %d (10.114.0.%d), %u players", astr(&g_host), g_node, g_node + 1, g_ni[LDN + 0x17]);
    set_state(ST_CONNECTED);
    pthread_mutex_unlock(&mu); return RES_OK;
}
Result zald_disconnect(void) { LOCKED(g_st == ST_CONNECTED, { leave_locked(); g_reason = 1; g_node = -1; set_state(ST_STATION); }); }
Result zald_netinfo(uint8_t *o) { LOCKED(g_st == ST_AP_CREATED || g_st == ST_CONNECTED, memcpy(o, g_ni, NI_SIZE)); }
Result zald_ip(uint32_t *a, uint32_t *m) { if (g_st == ST_NONE) return RES_FAIL; if (a) *a = g_vip ? g_vip : VIP_BASE | 1; if (m) *m = 0xFFFFFF00u; return RES_OK; }
Result zald_secparam(uint8_t *o) { LOCKED(g_st == ST_AP_CREATED || g_st == ST_CONNECTED, { memcpy(o, g_ni + LDN, 16); memcpy(o + 16, g_ni + 0x10, 16); }); }
Result zald_netcfg(uint8_t *o) {
    LOCKED(g_st == ST_AP_CREATED || g_st == ST_CONNECTED, { memset(o, 0, 0x20); memcpy(o, g_ni, 0x10); memcpy(o + 0x10, g_ni + 0x48, 2); o[0x12] = g_ni[LDN + 0x16]; memcpy(o + 0x14, node_at(g_ni, 0) + 0x2e, 2); });
}
