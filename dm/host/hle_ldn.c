// nn::ldn, local wireless (link battles, trades and Max Raids nearby), over the phone's Wi-Fi: the phones on one network play as consoles in range.
//   · access point (the game hosts): CreateNetwork builds the NetworkInfo from the phone's Wi-Fi address and announces it every 0.5 s (UDP broadcast, port 11452);
//     stations join over TCP (port 11453): the host checks the game's passphrase and its player limit, gives a node, and sends the node list to every member
//     whenever it changes (a member gone too); the state change event fires each time
//   · station (the game looks for others): Scan listens for the announcements (1 s) and returns those of the same game family (Sword and Shield play together,
//     as on a Switch) that pass the game's scan filter; Connect joins the host, then follows its node list; the host gone = signal lost
//   · the game's own traffic (battle, trade data) then goes over its sockets to the members' real Wi-Fi addresses (hle_net.c: the phone's sockets)
// With a room set (DM_RELAY / DM_RELAY_ROOM: the in-game menu's Online room) the same runs over the room server's virtual network instead (hle_relay.c): this phone's
// address is its virtual one (10.13.0.x), the announcements go to the network's broadcast, and joins and node lists are datagrams on port 11453 (the server link is TCP:
// they arrive, in order); a member gone is the server's notice.
// Off while mods are on (DM_MODS_ACTIVE, android_main.c boot_guard): Initialize reports failure, so the game says local play is unavailable. By default Sword / Shield
// are on Auto (from Y on: ldn_mode below) and the other games off (since v0.97): DM_LDN, the menu's Online page. Most Dynamax crash logs (the game's memory pool running
// dry, #211 #341) had local play hosting in the background the whole time (Pia threads made and dropped every few seconds)
// Structures (offsets in bytes) as switchbrew documents them: NetworkInfo 0x480 = NetworkId 0x20 (IntentId 0x10: LocalCommunicationId u64, SceneId u16 at +0xa;
// SessionId 0x10), CommonNetworkInfo 0x30 at +0x20 (Bssid 6, Ssid 0x22 {u8 length, 33 bytes}, Channel s16 +0x28, LinkLevel +0x2a, NetworkType +0x2b),
// LdnNetworkInfo 0x430 at +0x50 (ServerRandom 16, SecurityMode u16 +0x10, StationAcceptPolicy +0x12, NodeCountMax +0x16, NodeCount +0x17, 8 NodeInfo of 0x40 at
// +0x18 {Ipv4 u32, Mac 6, NodeId +0xa, IsConnected +0xb, UserName 0x21 +0xc, LocalCommunicationVersion s16 +0x2e}, AdvertiseDataSize u16 +0x21a, AdvertiseData 0x180 +0x21c)
#include "hle.h"
#include "dm_input.h"
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum { ST_NONE, ST_INIT, ST_AP, ST_AP_CREATED, ST_STATION, ST_CONNECTED, ST_ERROR };
enum { NI_SIZE = 0x480, LDN = 0x50, NODES = LDN + 0x18, NODE = 0x40, MAXN = 8, PORT_BEACON = 11452, PORT_JOIN = 11453 };
#include "ldn_info.h"
static const char MAGIC[8] = "PKLDN1\0";

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_state, g_reason, g_node = -1, g_beacon = -1, g_listen = -1, g_host = -1, g_member[MAXN];
static uint8_t g_ni[NI_SIZE], g_sec[0x44];   // the network (as the game reads it), the host's SecurityConfig
static void *_Atomic g_ev; static uint32_t g_ip, g_mask; static pthread_t g_th; static int g_th_on;
// the room server (hle_relay.c): the virtual network's sockets, the members by virtual address and port
int relay_start(void); int relay_active(void); uint32_t relay_vip(void); void relay_on_left(void (*fn)(uint32_t));
int relay_bind(int fd, const struct sockaddr_in *a); long relay_sendto(int fd, const void *b, unsigned long n, const struct sockaddr_in *to);
long relay_recvfrom(int fd, void *b, unsigned long n, int flags, struct sockaddr_in *from);
static int g_relay, g_solo, g_join = -1; static uint32_t g_maddr[MAXN]; static uint16_t g_mport[MAXN]; static struct sockaddr_in g_hostaddr;
// The mode (DM_LDN, live from the menu): 0 off, 1 Wi-Fi, 2 solo: a lobby on this phone alone, no sockets, so "Invite Others" at a Max Raid Den opens and the den skip works offline
// (the date-skip idea and first version: DaKaufeeBoii's Galar-Native-Android fork, GPL-3.0, 9bf47981)
// 3 Auto (Sword / Shield's default, DM_LDN unset): off until the player opens the Y-Comm (Y pressed), then on for AUTO_MS after the last press, and for as long as others
//   are in the session or an online room is joined. The game asks for local wireless all the time in the field (1,000 Initialize calls an hour, Y never pressed):
//   simply on, it would host in the background through every battle; simply off, Y ends in an error
enum { AUTO_MS = 10 * 60000 };
static _Atomic int g_ldn_mode = -1; static _Atomic uint64_t g_y_at; static _Atomic int g_in_room;
static uint64_t my_program(void);
static int is_galar(void) { uint64_t p = my_program(); return p == 0x0100ABF008968000ull || p == 0x01008DB008C2C000ull; }
static int parse_ldn_mode(const char *m) { return m && !strcmp(m, "solo") ? 2 : m && !strcmp(m, "1") ? 1 : m && !strcmp(m, "off") ? 0 : is_galar() ? 3 : 0; }
static uint64_t ms_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000; }
static int ldn_setting(void) { int m = atomic_load(&g_ldn_mode); if (m < 0) { m = parse_ldn_mode(getenv("DM_LDN")); int u = -1; if (!atomic_compare_exchange_strong(&g_ldn_mode, &u, m)) m = u; } return m; }
void dm_ldn_set_mode(const char *mode) { atomic_store(&g_ldn_mode, parse_ldn_mode(mode)); }
void dm_ldn_set_room(int in) { atomic_store(&g_in_room, in); }   // an online room joined / left (OnlineBridge.java, by the menu's DM_LDN_ROOM)
void dm_ldn_y(void) {   // the game's Y pressed (hle_hid.c, any source)
    if (ldn_setting() != 3) return;
    uint64_t t = ms_now(), was = atomic_exchange(&g_y_at, t); if (!was || t - was > AUTO_MS) LOG("[ldn] Y: local play on (Auto)"); }
static int ldn_others(void);
static int ldn_mode(void) {   // the mode now: Auto is on or off
    int m = ldn_setting(); if (m != 3) return m;
    uint64_t y = atomic_load(&g_y_at); return atomic_load(&g_in_room) || (y && ms_now() - y < AUTO_MS) || ldn_others() ? 1 : 0; }
static long vsend(int fd, const void *b, size_t n, uint32_t ip, uint16_t port) {   // a datagram on the virtual network
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(ip) }; return relay_sendto(fd, b, n, &to); }

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void ev(void) { void *e = g_ev; if (e) hle_signal_bound_system_event(e); }   // (none between Finalize and the next AttachStateChangeEvent: h_ldn_Fini; never bound here,
                                                                                     //   only by AttachStateChangeEvent: the game may have destroyed it already)
void ldn_signal_event(void) { ev(); }   // (hle_zald.c)
// ZA Recomp's local-wireless protocol (hle_zald.c): the Wi-Fi / VPN transport since 12-17 (the phones, and ZA Recomp PCs for Z-A, play together; two copies of the app on
//   one phone too). Chosen at Initialize when not in an online room (and not solo); DM_LDN_PROTO=old: the earlier protocol below (PKLDN1)
static int g_zald;
int zald_wanted(void); int zald_others(void); int zald_init(void); void zald_fini(void); int zald_state(void); int zald_reason(void); int zald_in_session(void);
Result zald_open_ap(void); Result zald_close_ap(void); Result zald_create(const uint8_t *nc, const uint8_t *sc, const uint8_t *uc); Result zald_destroy(void);
Result zald_adv(const void *d, uint64_t n); Result zald_policy(int p); Result zald_reject(uint32_t ip); Result zald_open_sta(void); Result zald_close_sta(void);
Result zald_scan(uint8_t *out, int *count, int max, const uint8_t *filter); Result zald_connect(const uint8_t *ni, const uint8_t *sc, const uint8_t *uc, int ver);
Result zald_disconnect(void); Result zald_netinfo(uint8_t *o); Result zald_ip(uint32_t *a, uint32_t *m); Result zald_secparam(uint8_t *o); Result zald_netcfg(uint8_t *o);
int dm_cheats_enabled(void);   // cheats.c
static int mods_on(void) { const char *m = getenv("DM_MODS_ACTIVE"); return (m && atoi(m) > 0) || dm_cheats_enabled() > 0; }   // (cheats count as mods)
// The games whose local play is one, as on a Switch: a Switch 2 edition (program ID 04...) counts as its Switch program (01...), and the two versions of a generation
//   pair up (Sword with Shield, Scarlet with Violet). The game itself then checks its own version and passphrase
static uint64_t family_id(uint64_t p) {
    if (p >> 56 == 0x04) p = (p & 0x00ffffffffffffffull) | 0x0100000000000000ull;   // Switch 2 edition
    static const uint64_t pair[][2] = { { 0x0100ABF008968000ull, 0x01008DB008C2C000ull },    // Sword, Shield
                                        { 0x0100A3D008C5C000ull, 0x01008F6008C5E000ull } };  // Scarlet, Violet
    for (unsigned i = 0; i < sizeof pair / sizeof pair[0]; i++) if (p == pair[i][1]) return pair[i][0];
    return p;
}
static int family(uint64_t a, uint64_t b) { return family_id(a) == family_id(b); }
static uint64_t my_program(void) { uint64_t dm_program_id(void); return dm_program_id(); }

// the phone's Wi-Fi address (the first IPv4 that is up and not loopback on a Wi-Fi interface: wlan*, then the phone's own hotspot swlan* / ap* / softap*, then a wired
//   eth* (USB adapters, emulators)), numeric (a.b.c.d = a << 24 | ...), as nn::ldn::Ipv4Address holds it. Never the mobile data interface (rmnet*, ccmni*): no other phone
//   can be reached there, and the game then hosted and searched all the time, in battles too (#211: every Dynamax crash log ran local play over mobile data,
//   100.x / 7.x carrier addresses; the S25+, local play off, never crashed). DM_LDN_ANY_IF=1 takes any interface, as before
static int wifi_addr(uint32_t *ip, uint32_t *mask) {
    struct ifaddrs *ia, *i; if (getifaddrs(&ia)) return 0; int found = 0;
    static const char *const pref[] = { "wlan", "swlan", "ap", "softap", "eth" };
    const char *any = getenv("DM_LDN_ANY_IF"); int passes = (int)(sizeof pref / sizeof *pref) + (any && atoi(any) > 0);
    for (int pass = 0; pass < passes && !found; pass++)
        for (i = ia; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
            if (pass < (int)(sizeof pref / sizeof *pref) && strncmp(i->ifa_name, pref[pass], strlen(pref[pass]))) continue;
            *ip = ntohl(((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr); *mask = i->ifa_netmask ? ntohl(((struct sockaddr_in *)i->ifa_netmask)->sin_addr.s_addr) : 0xffffff00u;
            found = 1; break;
        }
    freeifaddrs(ia); return found;
}
static void mac_of(uint32_t ip, uint8_t m[6]) { m[0] = 0x02; m[1] = 0x4b; m[2] = ip >> 24; m[3] = ip >> 16; m[4] = ip >> 8; m[5] = ip; }   // a locally administered MAC from the address
static void node_set(uint8_t *ni, int k, uint32_t ip, const char *name, int16_t ver) {
    uint8_t *n = ni + NODES + k * NODE; memset(n, 0, NODE);
    memcpy(n, &ip, 4); mac_of(ip, n + 4); n[0xa] = (uint8_t)k; n[0xb] = 1; strncpy((char *)n + 0xc, name, 0x20); memcpy(n + 0x2e, &ver, 2);
}
static int node_count(const uint8_t *ni) { int c = 0; for (int k = 0; k < MAXN; k++) if (ni[NODES + k * NODE + 0xb]) c++; return c; }
static int ldn_others(void) { if (g_zald) return zald_others(); return !g_solo && (g_state == ST_AP_CREATED || g_state == ST_CONNECTED) && node_count(g_ni) > 1; }   // (someone else in the session)
static void solo_start(const char *why) {   // (g_mu held) a lobby on this phone alone, no sockets
    static int seeded; if (!seeded++) srand((unsigned)time(NULL) ^ (unsigned)getpid());
    g_solo = 1; g_ip = 0x0A0D0001u; g_mask = 0xFFFF0000u;   /* 10.13.0.1: the game refuses a loopback address (DaKaufeeBoii d11f9b1) */
    for (int k = 0; k < MAXN; k++) g_member[k] = -1; g_state = ST_INIT; g_reason = 0;
    static const char *last; if (last != why) { last = why; LOG("[ldn] %s", why); } }

// ---------- the host side ----------
static int send_all(int fd, const void *b, size_t n) { const uint8_t *p = b; while (n) { ssize_t w = send(fd, p, n, MSG_NOSIGNAL); if (w <= 0) return 0; p += w; n -= (size_t)w; } return 1; }
static int recv_all(int fd, void *b, size_t n) { uint8_t *p = b; while (n) { ssize_t r = recv(fd, p, n, 0); if (r <= 0) return 0; p += r; n -= (size_t)r; } return 1; }
// the same, but all of it within ms: a byte now and then keeps nobody waiting (the lock is held)
static int recv_in(int fd, void *b, size_t n, int ms) {
    uint8_t *p = b; uint64_t end = ms_now() + (uint64_t)ms;
    while (n) { uint64_t t = ms_now(); struct pollfd pf = { fd, POLLIN, 0 }; if (t >= end || poll(&pf, 1, (int)(end - t)) <= 0) return 0; ssize_t r = recv(fd, p, n, MSG_DONTWAIT); if (r <= 0) return 0; p += r; n -= (size_t)r; }
    return 1; }
static void members_update_locked(void) {   // the node list to every member, the host's own event
    g_ni[LDN + 0x17] = (uint8_t)node_count(g_ni);
    if (g_relay) { uint8_t m[1 + NI_SIZE]; m[0] = 'N'; memcpy(m + 1, g_ni, NI_SIZE);
        for (int k = 1; k < MAXN; k++) if (g_maddr[k]) vsend(g_join, m, sizeof m, g_maddr[k], g_mport[k]);
        ev(); return; }
    for (int k = 1; k < MAXN; k++) if (g_member[k] >= 0) { uint8_t t = 'N'; if (!send_all(g_member[k], &t, 1) || !send_all(g_member[k], g_ni, NI_SIZE)) { close(g_member[k]); g_member[k] = -1; memset(g_ni + NODES + k * NODE, 0, NODE); } }
    g_ni[LDN + 0x17] = (uint8_t)node_count(g_ni); ev();
}
static void host_accept_locked(int fd) {   // a station's join: 'J', UserName[0x21], LocalCommunicationVersion s16, PassphraseSize u16, Passphrase[0x40]
    uint8_t j[1 + 0x21 + 2 + 2 + 0x40]; struct timeval tv = { 2, 0 }; setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);   // (a member that never reads does not hold the host)
    if (!recv_in(fd, j, sizeof j, 2000) || j[0] != 'J') { close(fd); return; }
    uint16_t pl; memcpy(&pl, j + 0x24, 2); uint16_t hl; memcpy(&hl, g_sec + 2, 2);
    int ok = pl == hl && !memcmp(j + 0x26, g_sec + 4, pl < 0x40 ? pl : 0x40) && !g_ni[LDN + 0x12];   // the game's passphrase; StationAcceptPolicy 0 = accept all
    int k = 1; while (ok && k < MAXN && (k < g_ni[LDN + 0x16] ? g_ni[NODES + k * NODE + 0xb] : 1)) k++;
    if (!ok || k >= MAXN || k >= g_ni[LDN + 0x16]) { uint8_t r = 'R'; send_all(fd, &r, 1); close(fd); LOG("[ldn] a station was refused (%s)", ok ? "the network is full" : "passphrase or accept policy"); return; }
    struct sockaddr_in a; socklen_t al = sizeof a; getpeername(fd, (struct sockaddr *)&a, &al);
    char name[0x21]; memcpy(name, j + 1, 0x20); name[0x20] = 0; int16_t ver; memcpy(&ver, j + 0x22, 2);
    node_set(g_ni, k, ntohl(a.sin_addr.s_addr), name, ver); g_member[k] = fd;
    uint8_t acc[2] = { 'A', (uint8_t)k }; send_all(fd, acc, 2);
    LOG("[ldn] %s joined as node %d (%s)", name, k, inet_ntoa(a.sin_addr));
    members_update_locked();
}
static void *host_main(void *p) {
    (void)p; struct sockaddr_in b = { .sin_family = AF_INET, .sin_port = htons(PORT_BEACON), .sin_addr.s_addr = htonl((g_ip & g_mask) | ~g_mask) };
    uint8_t pkt[8 + 8 + NI_SIZE]; uint64_t prog = my_program(); struct timespec last = {0};
    for (;;) {
        pthread_mutex_lock(&g_mu); if (g_state != ST_AP_CREATED) { pthread_mutex_unlock(&g_mu); break; }
        struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
        if ((now.tv_sec - last.tv_sec) * 1000 + (now.tv_nsec - last.tv_nsec) / 1000000 >= 500) {   // the announcement
            memcpy(pkt, MAGIC, 8); memcpy(pkt + 8, &prog, 8); memcpy(pkt + 16, g_ni, NI_SIZE);
            sendto(g_beacon, pkt, sizeof pkt, 0, (struct sockaddr *)&b, sizeof b); last = now; }
        struct pollfd pf[MAXN + 1]; int n = 0, who[MAXN + 1]; pf[n].fd = g_listen; pf[n].events = POLLIN; who[n++] = 0;
        for (int k = 1; k < MAXN; k++) if (g_member[k] >= 0) { pf[n].fd = g_member[k]; pf[n].events = POLLIN; who[n++] = k; }
        pthread_mutex_unlock(&g_mu);
        if (poll(pf, (nfds_t)n, 100) <= 0) continue;
        pthread_mutex_lock(&g_mu);
        if (g_state == ST_AP_CREATED) {
            if (pf[0].revents & POLLIN) { int fd = accept(g_listen, NULL, NULL); if (fd >= 0) host_accept_locked(fd); }
            for (int i = 1; i < n; i++) if (pf[i].revents & (POLLIN | POLLHUP | POLLERR)) {   // a member: anything it sends (or its closing) means it left
                char c; if (recv(pf[i].fd, &c, 1, MSG_DONTWAIT) <= 0 || c == 'D') { int k = who[i]; close(g_member[k]); g_member[k] = -1; memset(g_ni + NODES + k * NODE, 0, NODE);
                    LOG("[ldn] node %d left", k); members_update_locked(); } }
        }
        pthread_mutex_unlock(&g_mu);
    }
    return NULL;
}

static void host_join_relay_locked(const uint8_t *j, size_t n, const struct sockaddr_in *from) {   // a station's 'J' from the virtual network
    uint32_t ip = ntohl(from->sin_addr.s_addr); uint16_t port = ntohs(from->sin_port);
    for (int k = 1; k < MAXN; k++) if (g_maddr[k] == ip && g_mport[k] == port) { uint8_t a[2] = { 'A', (uint8_t)k }; vsend(g_join, a, 2, ip, port); members_update_locked(); return; }   // (a repeat)
    if (n < 1 + 0x21 + 2 + 2 + 0x40) return;
    uint16_t pl; memcpy(&pl, j + 0x24, 2); uint16_t hl; memcpy(&hl, g_sec + 2, 2);
    int ok = pl == hl && !memcmp(j + 0x26, g_sec + 4, pl < 0x40 ? pl : 0x40) && !g_ni[LDN + 0x12];
    int k = 1; while (k < g_ni[LDN + 0x16] && k < MAXN && g_ni[NODES + k * NODE + 0xb]) k++;
    if (!ok || k >= MAXN || k >= g_ni[LDN + 0x16]) { uint8_t r = 'R'; vsend(g_join, &r, 1, ip, port); LOG("[ldn] a station was refused (%s)", ok ? "the network is full" : "passphrase or accept policy"); return; }
    char name[0x21]; memcpy(name, j + 1, 0x20); name[0x20] = 0; int16_t ver; memcpy(&ver, j + 0x22, 2);
    node_set(g_ni, k, ip, name, ver); g_maddr[k] = ip; g_mport[k] = port;
    uint8_t a[2] = { 'A', (uint8_t)k }; vsend(g_join, a, 2, ip, port);
    struct in_addr ia = { htonl(ip) }; LOG("[ldn] %s joined as node %d (room, %s)", name, k, inet_ntoa(ia));
    members_update_locked();
}
static void *host_relay_main(void *p) {
    (void)p; uint8_t pkt[8 + 8 + NI_SIZE]; uint64_t prog = my_program(); struct timespec last = {0};
    for (;;) {
        pthread_mutex_lock(&g_mu); if (g_state != ST_AP_CREATED || !g_relay) { pthread_mutex_unlock(&g_mu); break; }
        struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
        if ((now.tv_sec - last.tv_sec) * 1000 + (now.tv_nsec - last.tv_nsec) / 1000000 >= 500) {
            memcpy(pkt, MAGIC, 8); memcpy(pkt + 8, &prog, 8); memcpy(pkt + 16, g_ni, NI_SIZE); vsend(g_beacon, pkt, sizeof pkt, (g_ip & g_mask) | ~g_mask, PORT_BEACON); last = now; }
        int fd = g_join; pthread_mutex_unlock(&g_mu);
        struct pollfd pf = { fd, POLLIN, 0 }; if (poll(&pf, 1, 100) <= 0) continue;
        uint8_t m[1 + 0x21 + 2 + 2 + 0x40 + 8]; struct sockaddr_in from; long r = relay_recvfrom(fd, m, sizeof m, MSG_DONTWAIT, &from); if (r <= 0) continue;
        pthread_mutex_lock(&g_mu);
        if (g_state == ST_AP_CREATED) {
            if (m[0] == 'J') host_join_relay_locked(m, (size_t)r, &from);
            else if (m[0] == 'D') { uint32_t ip = ntohl(from.sin_addr.s_addr);
                for (int k = 1; k < MAXN; k++) if (g_maddr[k] == ip) { g_maddr[k] = 0; memset(g_ni + NODES + k * NODE, 0, NODE); LOG("[ldn] node %d left", k); members_update_locked(); } }
        }
        pthread_mutex_unlock(&g_mu);
    }
    return NULL;
}
static void *station_relay_main(void *p) {   // the host's node lists over the virtual network
    (void)p;
    for (;;) {
        int fd; pthread_mutex_lock(&g_mu); fd = g_join; int st = g_state; pthread_mutex_unlock(&g_mu); if (fd < 0 || st != ST_CONNECTED) break;
        struct pollfd pf = { fd, POLLIN, 0 }; if (poll(&pf, 1, 200) <= 0) continue;
        uint8_t m[1 + NI_SIZE]; struct sockaddr_in from; long r = relay_recvfrom(fd, m, sizeof m, MSG_DONTWAIT, &from);
        if (r == (long)sizeof m && m[0] == 'N' && from.sin_addr.s_addr == g_hostaddr.sin_addr.s_addr) { ldn_info_clean(m + 1); pthread_mutex_lock(&g_mu); if (g_state == ST_CONNECTED) { memcpy(g_ni, m + 1, NI_SIZE); ev(); } pthread_mutex_unlock(&g_mu); }
    }
    return NULL;
}
// a member left the room (hle_relay.c; 0: the whole network is gone)
static void peer_left(uint32_t ip) {
    pthread_mutex_lock(&g_mu);
    if (g_state == ST_AP_CREATED) { for (int k = 1; k < MAXN; k++) if (g_maddr[k] && (!ip || g_maddr[k] == ip)) { g_maddr[k] = 0; memset(g_ni + NODES + k * NODE, 0, NODE); LOG("[ldn] node %d left (room)", k); members_update_locked(); } }
    else if (g_state == ST_CONNECTED && (!ip || ip == ntohl(g_hostaddr.sin_addr.s_addr))) { g_state = ST_STATION; g_reason = 6; g_node = -1; if (g_join >= 0) { close(g_join); g_join = -1; } LOG("[ldn] the host left the room (signal lost)"); ev(); }
    pthread_mutex_unlock(&g_mu);
}

// ---------- the station side ----------
static void *station_main(void *p) {   // the host's node list as it changes; the host gone = signal lost
    (void)p;
    for (;;) {
        uint8_t t; int fd; pthread_mutex_lock(&g_mu); fd = g_host; pthread_mutex_unlock(&g_mu); if (fd < 0) break;
        if (!recv_all(fd, &t, 1) || t != 'N') goto lost;
        uint8_t ni[NI_SIZE]; if (!recv_all(fd, ni, NI_SIZE)) goto lost;
        ldn_info_clean(ni);
        pthread_mutex_lock(&g_mu); if (g_state == ST_CONNECTED) { memcpy(g_ni, ni, NI_SIZE); ev(); } pthread_mutex_unlock(&g_mu);
        continue;
    lost:
        pthread_mutex_lock(&g_mu);
        if (g_state == ST_CONNECTED && g_host == fd) { close(g_host); g_host = -1; g_state = ST_STATION; g_reason = 6; g_node = -1; LOG("[ldn] the host is gone (signal lost)"); ev(); }
        pthread_mutex_unlock(&g_mu); break;
    }
    return NULL;
}

static void teardown_locked(void) {
    if (g_relay && g_join >= 0) { if (g_state == ST_CONNECTED) { uint8_t d = 'D'; relay_sendto(g_join, &d, 1, &g_hostaddr); } close(g_join); g_join = -1; }
    for (int k = 0; k < MAXN; k++) g_maddr[k] = 0;
    if (g_beacon >= 0) { close(g_beacon); g_beacon = -1; } if (g_listen >= 0) { close(g_listen); g_listen = -1; }
    for (int k = 0; k < MAXN; k++) if (g_member[k] >= 0) { close(g_member[k]); g_member[k] = -1; }
    if (g_host >= 0) { uint8_t d = 'D'; send_all(g_host, &d, 1); close(g_host); g_host = -1; }
    g_node = -1;
}
static void start_thread(void *(*fn)(void *)) { pthread_t t; if (!pthread_create(&t, NULL, fn, NULL)) pthread_detach(t); }

// ---------- the API ----------
HLE_FORCE("_ZN2nn3ldn10InitializeEv", "local wireless over the phone's Wi-Fi or a VPN (mods and cheats may stay on)", Result, h_ldn_Init, void) {
    pthread_mutex_lock(&g_mu); Result r = RES_OK; g_zald = 0;
    if (mods_on()) { static int said; if (!said++) LOG("[ldn] mods or cheats are on: local play stays on (the player's choice; play with the same mods as the others, or none)"); }
    int mode = ldn_mode(); const char *room = getenv("DM_RELAY_ROOM"); g_solo = 0; g_relay = 0;
    if (mode == 0 && !(room && *room)) { static int said; if (!said++) LOG("[ldn] local play is off (%s)", ldn_setting() == 3 ? "Auto: Y turns it on" : "menu: Online, Local play"); r = RES_FAIL; }
    else if (mode == 2 && !(room && *room)) solo_start("local play in solo mode: a lobby on this phone only (den skip)");   // (mods and cheats may stay on: nobody else joins)
    else if ((g_relay = getenv("DM_RELAY_ROOM") && *getenv("DM_RELAY_ROOM")) && !relay_start()) { LOG("[RED] [ldn] the online room could not be joined (see [relay] above): local play is off"); r = RES_FAIL; }
    else if (g_relay) { g_ip = relay_vip(); g_mask = 0xFFFF0000u; relay_on_left(peer_left); for (int k = 0; k < MAXN; k++) g_member[k] = -1; g_state = ST_INIT; g_reason = 0;
        struct in_addr a = { htonl(g_ip) }; LOG("[ldn] local play over the online room, this phone %s", inet_ntoa(a)); }
    else if (zald_wanted()) { g_zald = 1; int z = zald_init(); if (z) { g_zald = 0;
        // no network and no friend to reach (mobile data only, flight mode): Sword / Shield's Y-Comm opens all the same and finds nobody, in place of error 2618-0006.
        //   Each Initialize looks again, so a Wi-Fi network or a room that comes later is used
        if (z == -2 && is_galar()) solo_start("nobody can be reached (no Wi-Fi, no room, no friend's address): the Y-Comm opens on this phone alone"); else r = RES_FAIL; } }   // (hle_zald.c: ZA Recomp's protocol)
    else if (!wifi_addr(&g_ip, &g_mask)) { { static int said; if (!said++) LOG("[ldn] no Wi-Fi address: local play needs the phone on a Wi-Fi network (mobile data is not used for it)"); } r = RES_FAIL; }
    else { static int seeded; if (!seeded++) srand((unsigned)time(NULL) ^ g_ip ^ (unsigned)getpid());
           for (int k = 0; k < MAXN; k++) g_member[k] = -1; g_state = ST_INIT; g_reason = 0; struct in_addr a = { htonl(g_ip) }; LOG("[ldn] local play over Wi-Fi, this phone %s", inet_ntoa(a)); }
    pthread_mutex_unlock(&g_mu); return r;
}
int dm_ldn_in_session(void) { if (g_zald) return zald_in_session(); if (g_solo) return 0; int s = g_state; return s == ST_AP || s == ST_AP_CREATED || s == ST_STATION || s == ST_CONNECTED; }   // (whether a session is open; cheats keep running since 12-17)
HLE_FORCE("_ZN2nn3ldn8FinalizeEv", "local wireless: everything closed", void, h_ldn_Fini, void) {   // the state event goes with the session (as the service: after Finalize nothing signals it); the game attaches one again after its next Initialize. Signalling the
    //   old one there (Initialize's state change) bound a new kernel event over memory the game had destroyed or reused: Sword / Shield aborted in TryWaitSystemEvent (12-17)
    //   g_ev is cleared FIRST: zald_fini's own state change (-> none) signalled it before, and Shield still aborted after a second Initialize (12-17 again)
    if (ldn_others()) atomic_store(&g_y_at, ms_now());   // (played with others until now: Auto stays on for its time from here, the way back into the lobby)
    g_ev = NULL; if (g_zald) { zald_fini(); g_zald = 0; return; } pthread_mutex_lock(&g_mu); teardown_locked(); g_solo = 0; g_state = ST_NONE; pthread_mutex_unlock(&g_mu); g_ev = NULL; }
HLE_FORCE("_ZN2nn3ldn8GetStateEv", "local wireless state", int, h_ldn_State, void) { if (g_zald) return zald_state(); return g_state; }
HLE_FORCE("_ZN2nn3ldn22AttachStateChangeEventEPNS_2os15SystemEventTypeE", "local wireless state event: fires on every change", void, h_ldn_Attach, void *e) { hle_bind_system_event(e, 0); g_ev = e; }
HLE_FORCE("_ZN2nn3ldn19GetDisconnectReasonEv", "local wireless: why the last network ended", int, h_ldn_DiscReason, void) { if (g_zald) return zald_reason(); return g_reason; }

HLE_FORCE("_ZN2nn3ldn15OpenAccessPointEv", "local wireless: host mode", Result, h_ldn_OpenAp, void) { if (g_zald) return zald_open_ap(); if (g_state != ST_INIT) return RES_FAIL; g_state = ST_AP; ev(); return RES_OK; }
HLE_FORCE("_ZN2nn3ldn16CloseAccessPointEv", "local wireless: host mode left", Result, h_ldn_CloseAp, void) { if (g_zald) return zald_close_ap();
    pthread_mutex_lock(&g_mu); teardown_locked(); g_state = ST_INIT; ev(); pthread_mutex_unlock(&g_mu); return RES_OK; }
static Result create(const uint8_t *nc, const uint8_t *sc, const uint8_t *uc) { if (g_zald) return zald_create(nc, sc, uc);
    pthread_mutex_lock(&g_mu);
    if (g_state != ST_AP) { pthread_mutex_unlock(&g_mu); return RES_FAIL; }
    memset(g_ni, 0, NI_SIZE); memcpy(g_ni, nc, 0x10);                                            // IntentId
    for (int i = 0; i < 16; i++) { g_ni[0x10 + i] = (uint8_t)rand(); g_ni[LDN + i] = (uint8_t)rand(); }   // SessionId, ServerRandom
    mac_of(g_ip, g_ni + 0x20);                                                                   // Bssid
    char ssid[33]; snprintf(ssid, sizeof ssid, "pkldn%08x%08x", (unsigned)rand(), (unsigned)rand()); g_ni[0x26] = (uint8_t)strlen(ssid); memcpy(g_ni + 0x27, ssid, strlen(ssid));
    int16_t ch; memcpy(&ch, nc + 0x10, 2); if (ch <= 0) ch = 6; memcpy(g_ni + 0x48, &ch, 2); g_ni[0x4a] = 3; g_ni[0x4b] = 2;   // channel, link level, LDN network
    memcpy(g_ni + LDN + 0x10, sc, 2); g_ni[LDN + 0x12] = 0; g_ni[LDN + 0x13] = 3;                 // security mode, accept all, version
    g_ni[LDN + 0x16] = nc[0x12] && nc[0x12] <= MAXN ? nc[0x12] : MAXN;                          // node count max
    int16_t ver; memcpy(&ver, nc + 0x14, 2); node_set(g_ni, 0, g_ip, (const char *)uc, ver); g_ni[LDN + 0x17] = 1;
    memcpy(g_sec, sc, sizeof g_sec);
    if (g_solo) { g_state = ST_AP_CREATED; g_node = 0; ev(); LOG("[ldn] hosting a solo lobby (den skip)"); pthread_mutex_unlock(&g_mu); return RES_OK; }
    if (g_relay) {   // in a room: the announcement and the joins over the virtual network
        g_beacon = socket(AF_INET, SOCK_DGRAM, 0); g_join = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in ja = { .sin_family = AF_INET, .sin_port = htons(PORT_JOIN), .sin_addr.s_addr = htonl(g_ip) };
        if (g_beacon < 0 || g_join < 0 || relay_bind(g_join, &ja)) { LOG("[RED] [ldn] cannot host in the room: %s", strerror(errno)); teardown_locked(); pthread_mutex_unlock(&g_mu); return RES_FAIL; }
        g_state = ST_AP_CREATED; g_node = 0; start_thread(host_relay_main); ev();
        LOG("[ldn] hosting in the online room: up to %d players", g_ni[LDN + 0x16]);
        pthread_mutex_unlock(&g_mu); return RES_OK;
    }
    int one = 1; g_beacon = socket(AF_INET, SOCK_DGRAM, 0); setsockopt(g_beacon, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    g_listen = socket(AF_INET, SOCK_STREAM, 0); setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PORT_JOIN), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (g_beacon < 0 || g_listen < 0 || bind(g_listen, (struct sockaddr *)&a, sizeof a) || listen(g_listen, 8)) {
        LOG("[RED] [ldn] cannot host: %s (port %d)", strerror(errno), PORT_JOIN); teardown_locked(); pthread_mutex_unlock(&g_mu); return RES_FAIL; }
    g_state = ST_AP_CREATED; g_node = 0; start_thread(host_main); ev();
    LOG("[ldn] hosting: up to %d players, announced on port %d", g_ni[LDN + 0x16], PORT_BEACON);
    pthread_mutex_unlock(&g_mu); return RES_OK;
}
HLE_FORCE("_ZN2nn3ldn13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE", "local wireless: host a network over Wi-Fi", Result, h_ldn_Create,
          const uint8_t *nc, const uint8_t *sc, const uint8_t *uc) { return create(nc, sc, uc); }
HLE_FORCE("_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE", "local wireless: host a network over Wi-Fi",
          Result, h_ldn_CreateP, const uint8_t *nc, const uint8_t *sc, const void *sp, const uint8_t *uc, int n, const void *e) { (void)sp; (void)n; (void)e; return create(nc, sc, uc); }
HLE_FORCE("_ZN2nn3ldn14DestroyNetworkEv", "local wireless: the hosted network ends", Result, h_ldn_Destroy, void) { if (g_zald) return zald_destroy();
    pthread_mutex_lock(&g_mu); if (g_state != ST_AP_CREATED) { pthread_mutex_unlock(&g_mu); return RES_FAIL; }
    teardown_locked(); g_state = ST_AP; g_reason = 3; ev(); pthread_mutex_unlock(&g_mu); return RES_OK; }
HLE_FORCE("_ZN2nn3ldn16SetAdvertiseDataEPKvm", "local wireless: the host's advertise data, sent with its announcements", Result, h_ldn_Adv, const void *d, uint64_t n) { if (g_zald) return zald_adv(d, n);
    if (n > 0x180) return RES_FAIL; pthread_mutex_lock(&g_mu); uint16_t s = (uint16_t)n; memcpy(g_ni + LDN + 0x21a, &s, 2); memset(g_ni + LDN + 0x21c, 0, 0x180); if (n) memcpy(g_ni + LDN + 0x21c, d, n);
    if (g_state == ST_AP_CREATED) members_update_locked(); pthread_mutex_unlock(&g_mu); return RES_OK; }
HLE_FORCE("_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE", "local wireless: who may join", Result, h_ldn_Policy, int p) { if (g_zald) return zald_policy(p); g_ni[LDN + 0x12] = (uint8_t)p; return RES_OK; }
HLE_FORCE("_ZN2nn3ldn20AddAcceptFilterEntryENS0_10MacAddressE", "local wireless: accept filter (all accepted)", Result, h_ldn_Filter, uint64_t mac) { (void)mac; return RES_OK; }
HLE_FORCE("_ZN2nn3ldn6RejectENS0_11Ipv4AddressE", "local wireless: a member sent away", Result, h_ldn_Reject, uint32_t ip) { if (g_zald) return zald_reject(ip);
    pthread_mutex_lock(&g_mu);
    for (int k = 1; k < MAXN; k++) if (g_member[k] >= 0 && rd32(g_ni + NODES + k * NODE) == ip) { close(g_member[k]); g_member[k] = -1; memset(g_ni + NODES + k * NODE, 0, NODE); members_update_locked(); }
    pthread_mutex_unlock(&g_mu); return RES_OK; }

HLE_FORCE("_ZN2nn3ldn11OpenStationEv", "local wireless: join mode", Result, h_ldn_OpenSta, void) { if (g_zald) return zald_open_sta(); if (g_state != ST_INIT) return RES_FAIL; g_state = ST_STATION; ev(); return RES_OK; }
HLE_FORCE("_ZN2nn3ldn12CloseStationEv", "local wireless: join mode left", Result, h_ldn_CloseSta, void) { if (g_zald) return zald_close_sta();
    pthread_mutex_lock(&g_mu); teardown_locked(); g_state = ST_INIT; ev(); pthread_mutex_unlock(&g_mu); return RES_OK; }
// ScanFilter 0x60: NetworkId 0x20, NetworkType +0x20, Bssid +0x24, Ssid +0x2a, Flag +0x5c (1 LocalCommunicationId, 2 SessionId, 4 NetworkType, 8 Bssid, 16 Ssid, 32 SceneId, 64 IntentId, 128 NetworkId)
static int passes(const uint8_t *ni, const uint8_t *f) {
    uint32_t fl = rd32(f + 0x5c);
    if ((fl & (1 | 64 | 128)) && memcmp(ni, f, 8)) return 0;
    if ((fl & (32 | 64 | 128)) && memcmp(ni + 0xa, f + 0xa, 2)) return 0;
    if ((fl & (2 | 128)) && memcmp(ni + 0x10, f + 0x10, 16)) return 0;
    if ((fl & 16) && memcmp(ni + 0x26, f + 0x2a, 0x22)) return 0;
    return 1;
}
static Result scan(uint8_t *out, int *count, int max, const uint8_t *filter) { if (g_zald) return zald_scan(out, count, max, filter);
    if (count) *count = 0; if (g_state != ST_STATION && g_state != ST_AP && g_state != ST_AP_CREATED) return RES_FAIL;   // (a host may scan too)
    if (g_solo) { usleep(300000); return RES_OK; }   // (nobody else to find; a real scan's time, as the game scans again at once)
    int s = socket(AF_INET, SOCK_DGRAM, 0), one = 1; if (s < 0) return RES_FAIL;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PORT_BEACON), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (g_relay) { struct sockaddr_in va = { .sin_family = AF_INET, .sin_port = htons(PORT_BEACON), .sin_addr.s_addr = htonl(g_ip) }; if (relay_bind(s, &va)) { close(s); return RES_OK; } }
    else if (bind(s, (struct sockaddr *)&a, sizeof a)) { close(s); LOG("[ldn] scan: cannot listen on port %d (%s)", PORT_BEACON, strerror(errno)); return RES_OK; }
    struct timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0); int n = 0; uint64_t prog = my_program();
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &t); int left = 1000 - (int)((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000); if (left <= 0 || n >= max) break;
        struct pollfd pf = { s, POLLIN, 0 }; if (poll(&pf, 1, left) <= 0) break;
        uint8_t pkt[8 + 8 + NI_SIZE]; ssize_t r = recv(s, pkt, sizeof pkt, 0); if (r != (ssize_t)sizeof pkt || memcmp(pkt, MAGIC, 8)) continue;
        uint64_t p; memcpy(&p, pkt + 8, 8); ldn_info_clean(pkt + 16); const uint8_t *ni = pkt + 16;
        if (!family(p, prog) || rd32(ni + NODES) == g_ip || (filter && !passes(ni, filter))) continue;   // another game, this phone itself, or the game's filter
        int dup = 0; for (int i = 0; i < n; i++) if (!memcmp(out + i * NI_SIZE + 0x10, ni + 0x10, 16)) dup = 1;
        if (!dup) memcpy(out + (n++) * NI_SIZE, ni, NI_SIZE);
    }
    close(s); if (count) *count = n;
    if (n) LOG("[ldn] scan: %d network%s found", n, n == 1 ? "" : "s");
    return RES_OK;
}
HLE_FORCE("_ZN2nn3ldn4ScanEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", "local wireless scan over Wi-Fi (1 s)", Result, h_ldn_Scan, uint8_t *out, int *n, int max, const uint8_t *f, int ch) { (void)ch; return scan(out, n, max, f); }
HLE_FORCE("_ZN2nn3ldn11ScanPrivateEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", "local wireless scan over Wi-Fi (1 s)", Result, h_ldn_ScanP, uint8_t *out, int *n, int max, const uint8_t *f, int ch) { (void)ch; return scan(out, n, max, f); }
static Result join(const uint8_t *ni, const uint8_t *sc, const uint8_t *uc, int ver) { if (g_zald) return zald_connect(ni, sc, uc, ver);
    pthread_mutex_lock(&g_mu);
    if (g_state != ST_STATION) { pthread_mutex_unlock(&g_mu); return RES_FAIL; }
    uint32_t hip = rd32(ni + NODES); struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PORT_JOIN), .sin_addr.s_addr = htonl(hip) };
    if (g_relay) {
        int fd = socket(AF_INET, SOCK_DGRAM, 0); uint8_t j[1 + 0x21 + 2 + 2 + 0x40] = { 'J' }; memcpy(j + 1, uc, 0x21); int16_t v = (int16_t)ver; memcpy(j + 0x22, &v, 2); memcpy(j + 0x24, sc + 2, 2); memcpy(j + 0x26, sc + 4, 0x40);
        int node = -1;
        for (int tries = 0; fd >= 0 && tries < 6 && node < 0; tries++) {   // (the answer comes back on this socket's port)
            relay_sendto(fd, j, sizeof j, &a);
            struct pollfd pf = { fd, POLLIN, 0 }; pthread_mutex_unlock(&g_mu); int pr = poll(&pf, 1, 500); pthread_mutex_lock(&g_mu); if (pr <= 0) continue;
            uint8_t m[1 + NI_SIZE]; struct sockaddr_in from; long r = relay_recvfrom(fd, m, sizeof m, MSG_DONTWAIT, &from);
            if (r < 1 || from.sin_addr.s_addr != a.sin_addr.s_addr) continue;   // (the host's word only)
            if (m[0] == 'R') break;
            if (r >= 2 && m[0] == 'A' && m[1] >= 1 && m[1] < MAXN) node = m[1];
        }
        if (node < 0) { LOG("[ldn] could not join %s in the room", inet_ntoa(a.sin_addr)); if (fd >= 0) close(fd); pthread_mutex_unlock(&g_mu); return RES_FAIL; }
        memcpy(g_ni, ni, NI_SIZE); g_join = fd; g_hostaddr = a; g_node = node; g_state = ST_CONNECTED; g_reason = 0; start_thread(station_relay_main); ev();
        LOG("[ldn] joined %s in the room as node %d", inet_ntoa(a.sin_addr), g_node);
        pthread_mutex_unlock(&g_mu); return RES_OK;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0); struct timeval tv = { 3, 0 }; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    uint8_t j[1 + 0x21 + 2 + 2 + 0x40] = { 'J' }; memcpy(j + 1, uc, 0x21); int16_t v = (int16_t)ver; memcpy(j + 0x22, &v, 2); memcpy(j + 0x24, sc + 2, 2); memcpy(j + 0x26, sc + 4, 0x40);
    uint8_t acc[2] = { 0, 0 };
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) || !send_all(fd, j, sizeof j) || !recv_in(fd, acc, 2, 3000) || acc[0] != 'A' || acc[1] < 1 || acc[1] >= MAXN) {
        LOG("[ldn] could not join %s (%s)", inet_ntoa(a.sin_addr), fd >= 0 && acc[0] == 'R' ? "refused" : strerror(errno)); if (fd >= 0) close(fd);
        pthread_mutex_unlock(&g_mu); return RES_FAIL; }
    uint8_t t; if (!recv_in(fd, &t, 1, 3000) || t != 'N' || !recv_in(fd, g_ni, NI_SIZE, 3000)) { close(fd); pthread_mutex_unlock(&g_mu); return RES_FAIL; }
    ldn_info_clean(g_ni); tv.tv_sec = 0; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);   // (from here on the list comes when it changes: no end to the wait)
    g_host = fd; g_node = acc[1]; g_state = ST_CONNECTED; g_reason = 0; start_thread(station_main); ev();
    LOG("[ldn] joined %s as node %d", inet_ntoa(a.sin_addr), g_node);
    pthread_mutex_unlock(&g_mu); return RES_OK;
}
HLE_FORCE("_ZN2nn3ldn7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEiNS0_13ConnectOptionE", "local wireless: join a network over Wi-Fi", Result, h_ldn_Connect,
          const uint8_t *ni, const uint8_t *sc, const uint8_t *uc, int v, int o) { (void)o; return join(ni, sc, uc, v); }
HLE_FORCE("_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE", "local wireless: join (private: unsupported)",
          Result, h_ldn_ConnectP, const void *a, const void *b, const void *c, const void *d, int v, int o) { (void)a; (void)b; (void)c; (void)d; (void)v; (void)o; return RES_FAIL; }
HLE_FORCE("_ZN2nn3ldn10DisconnectEv", "local wireless: leave the network", Result, h_ldn_Disc, void) { if (g_zald) return zald_disconnect();
    pthread_mutex_lock(&g_mu); if (g_state != ST_CONNECTED) { pthread_mutex_unlock(&g_mu); return RES_FAIL; }
    teardown_locked(); g_state = ST_STATION; g_reason = 1; ev(); pthread_mutex_unlock(&g_mu); return RES_OK; }

HLE_FORCE("_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE", "local wireless: the network as it is now", Result, h_ldn_NetInfo, uint8_t *o) { if (g_zald) return zald_netinfo(o);
    pthread_mutex_lock(&g_mu); int ok = g_state == ST_AP_CREATED || g_state == ST_CONNECTED; if (ok) memcpy(o, g_ni, NI_SIZE); pthread_mutex_unlock(&g_mu); return ok ? RES_OK : RES_FAIL; }
HLE_FORCE("_ZN2nn3ldn14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE", "local wireless: this phone's Wi-Fi address", Result, h_ldn_Ip, uint32_t *a, uint32_t *m) { if (g_zald) return zald_ip(a, m);
    if (g_state == ST_NONE) return RES_FAIL; if (a) *a = g_ip; if (m) *m = g_mask; return RES_OK; }
HLE_FORCE("_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE", "local wireless: the network's security parameter", Result, h_ldn_SecPrm, uint8_t *o) { if (g_zald) return zald_secparam(o);
    if (g_state != ST_AP_CREATED && g_state != ST_CONNECTED) return RES_FAIL; memcpy(o, g_ni + LDN, 16); memcpy(o + 16, g_ni + 0x10, 16); return RES_OK; }
HLE_FORCE("_ZN2nn3ldn16GetNetworkConfigEPNS0_13NetworkConfigE", "local wireless: the network's config", Result, h_ldn_NetCfg, uint8_t *o) { if (g_zald) return zald_netcfg(o);
    if (g_state != ST_AP_CREATED && g_state != ST_CONNECTED) return RES_FAIL;
    memset(o, 0, 0x20); memcpy(o, g_ni, 0x10); memcpy(o + 0x10, g_ni + 0x48, 2); o[0x12] = g_ni[LDN + 0x16]; memcpy(o + 0x14, g_ni + NODES + 0x2e, 2); return RES_OK; }

// One-tap den reroll (the in-game menu's "Reroll den", − and R together on a controller): in a solo lobby (Invite Others at a Max Raid Den), the game's clock a day on
//   (hle_time.c), then out of the lobby as a player would: B, A on the "quit?" prompt; the lobby's end is watched here (the game destroys the network), so a prompt whose
//   cursor sat on No is seen and taken again with Up. Then A at the den, which shows its new Pokémon. Outside a solo lobby nothing happens
int dm_ldn_solo_lobby(void) { return g_solo && g_state == ST_AP_CREATED; }
int64_t dm_rtc_advance_days(int32_t days);   // hle_time.c
void front_rtc_offset_saved(int64_t off) __attribute__((weak));   // android_main.c: the offset into the settings, for the next start
static _Atomic int g_reroll_busy;
static int lobby_closed_within(int ms) { for (int t = 0; t < ms; t += 50) { if (!dm_ldn_solo_lobby()) return 1; usleep(50000); } return !dm_ldn_solo_lobby(); }
static void tap(uint64_t b) { dm_input_press_frames(b, 150000000ull, 4); }
static void *reroll_main(void *p) {
    usleep((useconds_t)(intptr_t)p * 1000);   // (the menu closing first)
    if (!dm_ldn_solo_lobby()) { LOG("[den] reroll: not in a solo den lobby, nothing done"); goto out; }
    int64_t off = dm_rtc_advance_days(1); if (front_rtc_offset_saved) front_rtc_offset_saved(off);
    tap(DM_BTN_B);
    if (!lobby_closed_within(1200)) { tap(DM_BTN_A); }
    if (!lobby_closed_within(4000)) {   // (the prompt's cursor on No: back to the lobby; again, Up to Yes)
        LOG("[den] reroll: still in the lobby, the prompt again with Yes"); tap(DM_BTN_B); usleep(700000); tap(DM_BTN_UP); usleep(300000); tap(DM_BTN_A);
        if (!lobby_closed_within(4000)) { LOG("[den] reroll: the lobby stayed open; the clock is on a day, quit with B"); goto out; } }
    LOG("[den] reroll: lobby left, game clock +%lld d; the den again", (long long)(off / 86400));
    usleep(2500000); tap(DM_BTN_A);
out:
    atomic_store(&g_reroll_busy, 0); return NULL;
}
int dm_den_reroll(int delay_ms) {
    if (!dm_ldn_solo_lobby()) return 0;
    int z = 0; if (!atomic_compare_exchange_strong(&g_reroll_busy, &z, 1)) return 1;
    pthread_t t; if (pthread_create(&t, NULL, reroll_main, (void *)(intptr_t)delay_ms)) { atomic_store(&g_reroll_busy, 0); return 0; }
    pthread_detach(t); return 1;
}

// For nifm's local mode (hle_offline.c): local play is enabled (the menu's Local play, solo, or an online room)
int dm_ldn_wanted(void) { const char *room = getenv("DM_RELAY_ROOM"); return ldn_mode() != 0 || (room && *room); }
