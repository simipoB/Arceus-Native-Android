// hle_zald.c and hostile packets: what another device on the Wi-Fi, a VPN or in an online room may send, straight into tp_recv. Nothing read past the packet (a guard page
//   follows it), no session taken over, no seat or message lost to a stranger, no size beyond its field handed to the game.
// cc -O1 -g -fsanitize=address,undefined -I.. -I<dir with game_profile.h> t_zald_hostile.c -o t_zald_hostile -lpthread   (in a network namespace: unshare -rn; about 2 s)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>
static _Atomic int t_sent[16]; static struct sockaddr_in t_to[16]; static uint64_t t_skip;   // packets sent, by type, and to whom last; the clock moved on
static ssize_t t_sendto(int fd, const void *b, size_t n, int fl, const struct sockaddr *to, socklen_t l) { const uint8_t *p = b; (void)fd; (void)fl;
    if (n >= 12 && !memcmp(p, "ZALD", 4) && p[8] < 16) { t_to[p[8]] = *(const struct sockaddr_in *)to; atomic_fetch_add(&t_sent[p[8]], 1); } (void)l; return (ssize_t)n; }
static int t_clock(clockid_t c, struct timespec *t) { int r = (clock_gettime)(c, t); if (c == CLOCK_MONOTONIC) t->tv_sec += (time_t)(t_skip / 1000); return r; }
#define sendto(...) t_sendto(__VA_ARGS__)
#define clock_gettime(...) t_clock(__VA_ARGS__)
#include "../hle_zald.c"
#undef sendto
uint64_t g_t0_ns; void ldn_signal_event(void) { }
static int bad; static void ck(int ok, const char *s) { printf("%s  %s\n", ok ? "ok  " : "FAIL", s); bad += !ok; }
static Addr at(const char *ip, int port) { Addr a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) }; inet_pton(AF_INET, ip, &a.sin_addr); return a; }
static uint8_t *page; static long pg;
static void in(const Addr *from, int type, int node, const void *b, size_t n) {   // the packet ends where a page that cannot be read begins
    TpHdr h = { TP_MAGIC, 0x11223344u + ntohs(from->sin_port), (uint8_t)type, (uint8_t)node, (uint16_t)n }; uint8_t *p = page + pg - (sizeof h + n); memcpy(p, &h, sizeof h); if (n) memcpy(p + sizeof h, b, n);
    tp_recv(p, (int)(sizeof h + n), from); }
static void net(uint8_t *ni, int sid, int players) { memset(ni, 0, NI_SIZE); memcpy(ni, "raidraid", 8); memset(ni + 0x10, sid, 16); ni[0x26] = 32; ni[LDN + 0x16] = 4; uint8_t nm[0x21] = "Host"; for (int k = 0; k < players; k++) node_fill(ni, k, nm, 1); recount(ni); }
static void want(uint8_t *c, const char *name) { memset(c, 0, 0x32 + 2 + 0x40); memcpy(c, g_ni + 0x10, 16); snprintf((char *)c + 0x10, 0x20, "%s", name); }
static void *joiner(void *p) { static uint8_t sc[0x44], uc[0x30] = "Me"; *(Result *)p = zald_connect(g_heard[0].ni, sc, uc, 1); return NULL; }
int main(void) {
    pg = sysconf(_SC_PAGESIZE); page = mmap(NULL, (size_t)pg * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); mprotect(page + pg, (size_t)pg, PROT_NONE);
    setenv("DM_LDN_LOOPBACK", "1", 1); zald_init(); uint8_t ni[NI_SIZE], c[0x32 + 2 + 0x40]; Addr host = at("192.168.1.10", 47810), evil = at("192.168.1.66", 47810), room = at("127.0.0.1", 50001); memcpy(&g_comm, "raidraid", 8);
    // as the one who searches and joins
    zald_open_sta(); net(ni, 7, 1); in(&host, TP_ADV, 0, ni, NI_SIZE); in(&evil, TP_ADV, 0, ni, NI_SIZE);
    ck(same(&g_heard[0].from, &host), "a host's announcement repeated by someone else: players still go to the host");
    t_skip += 2000; in(&evil, TP_ADV, 0, ni, NI_SIZE); ck(same(&g_heard[0].from, &evil), "the same network from another address once the first is silent (a host that changed networks)");
    in(&evil, TP_CLOSE, 0, NULL, 0); in(&room, TP_ADV, 0, ni, NI_SIZE); in(&host, TP_ADV, 0, ni, NI_SIZE); ck(same(&g_heard[0].from, &host), "heard through the room and on the Wi-Fi: the Wi-Fi");
    for (int i = 0; i < 20; i++) { Addr a = at("192.168.1.66", 40000 + i); uint8_t o[NI_SIZE]; net(o, 100 + i, 1); memcpy(o, "otherapp", 8); in(&a, TP_ADV, 0, o, NI_SIZE); }
    { int there = 0; for (int i = 0; i < 8; i++) there |= g_heard[i].at && g_heard[i].ni[0x10] == 7; ck(there, "20 networks of another game: ours still listed"); }
    { uint8_t o[NI_SIZE]; net(o, 9, 1); o[0x26] = 255; o[LDN + 0x16] = o[LDN + 0x17] = 255; o[NODES + 0xa] = 200; memset(o + NODES + 0xc, 'A', 0x21); o[ADVSIZE] = o[ADVSIZE + 1] = 0xff; Addr a = at("192.168.1.77", 47810); in(&a, TP_ADV, 0, o, NI_SIZE);
      const uint8_t *g = NULL; for (int i = 0; i < 8; i++) if (g_heard[i].at && g_heard[i].ni[0x10] == 9) g = g_heard[i].ni; uint16_t s = 0; if (g) memcpy(&s, g + ADVSIZE, 2);
      ck(g && s <= 0x180 && g[0x26] <= 32 && g[LDN + 0x16] <= 8 && g[LDN + 0x17] <= 8 && g[NODES + 0xa] == 0 && g[NODES + 0xc + 0x20] == 0, "sizes, counts and names beyond their fields never reach the game"); }
    for (int i = 0; i < 8; i++) g_heard[i].at = 0;
    in(&host, TP_ADV, 0, ni, NI_SIZE); if (!g_heard[0].at) { memcpy(g_heard[0].ni, ni, NI_SIZE); g_heard[0].from = host; g_heard[0].at = now_ms(); }
    for (int node = 255; node; node = node == 255 ? 8 : node == 8 ? 2 : 0) {
        Result r = 99; pthread_t t; net(ni, 7, 3); memcpy(node_at(ni, 2) + 0xc, "Me\0\0", 4); pthread_create(&t, NULL, joiner, &r); usleep(60000); in(&host, TP_ACCEPT, node, ni, NI_SIZE); pthread_join(t, NULL);
        if (node == 2) { ck(r == RES_OK && g_node == 2, "a proper answer: joined"); break; }
        char w[80]; snprintf(w, sizeof w, "the host gives us seat %d: not joined", node); ck(r != RES_OK && g_st == ST_STATION, w); g_heard[0].at = now_ms(); in(&host, TP_ADV, 0, ni, NI_SIZE); }
    in(&host, TP_ADV, 0, ni, NI_SIZE); in(&evil, TP_CLOSE, 0, NULL, 0); in(&evil, TP_NETINFO, 0, ni, NI_SIZE); ck(g_st == ST_CONNECTED, "a stranger cannot end our session");
    { uint8_t o[NI_SIZE]; memcpy(o, ni, NI_SIZE); o[ADVSIZE + 1] = 0xff; in(&host, TP_NETINFO, 0, o, NI_SIZE); uint16_t s; memcpy(&s, g_ni + ADVSIZE, 2); ck(s <= 0x180, "the host's own list: its sizes checked too"); }
    zald_disconnect(); zald_close_sta();
    // as the host
    uint8_t nc[0x20] = { 0 }, sc[0x44] = { 0 }, uc[0x30] = "Me"; memcpy(nc, "raidraid", 8); nc[0x12] = 8; zald_open_ap(); ck(zald_create(nc, sc, uc) == RES_OK, "hosting");
    Addr pal = at("192.168.1.20", 47810); want(c, "Pal"); in(&pal, TP_CONNECT, 0, c, sizeof c); in(&pal, TP_ALIVE, 1, "\0\0\0\0\0\0\0\0", 8);
    for (int i = 0; i < 9; i++) { Addr a = at("192.168.1.66", 41000 + i); want(c, "Ghost"); in(&a, TP_CONNECT, 0, c, 0x32); } ck(g_ni[LDN + 0x17] == 8, "nine who only ask for a seat: the network is full");
    { uint8_t half[4 + FRAG_MAX] = { 1, 0, 0, 2 }, rest[4 + 100] = { 1, 0, 1, 2 }; uint32_t src = VIP_BASE | 2, dst = VIP_BASE | 1; memcpy(half + 4, &src, 4); memcpy(half + 12, &dst, 4); uint64_t rx0 = g_stat.rx;
      in(&pal, TP_FRAG, 0, half, sizeof half); for (int i = 0; i < 40; i++) { Addr a = at("192.168.1.99", 42000 + i); in(&a, TP_FRAG, 0, half, sizeof half); } in(&pal, TP_FRAG, 0, rest, sizeof rest);
      ck(g_stat.rx == rx0 + 1, "40 strangers' half messages: the player's own message still arrives"); }
    { int n = atomic_load(&t_sent[TP_ADV]); for (int i = 0; i < 500; i++) in(&evil, TP_PROBE, 0, NULL, 0); int one = atomic_load(&t_sent[TP_ADV]) - n; for (int i = 0; i < 500; i++) { Addr a = at("203.0.113.5", 1000 + i); in(&a, TP_PROBE, 0, NULL, 0); } int all = atomic_load(&t_sent[TP_ADV]) - n;
      printf("      %d and %d answers\n", one, all); ck(one <= 20 && all <= 120, "1000 questions: few answers"); }
    for (int i = 0; i < 4; i++) { t_skip += 10000; in(&pal, TP_ALIVE, 1, "\0\0\0\0\0\0\0\0", 8); usleep(260000); } ck(g_ni[LDN + 0x17] == 2 && node_on(g_ni, 1), "the silent ones lose their seats after half a minute, the player stays");
    { Addr a = at("192.168.1.66", 43000), b = at("192.168.1.66", 43001); want(c, "Rude"); in(&a, TP_CONNECT, 0, c, sizeof c); ck(node_on(g_ni, 2) && dm_ldn_kick(2), "removed by the host"); in(&b, TP_CONNECT, 0, c, sizeof c); ck(!node_on(g_ni, 2), "not back in from another port");
      Addr x = at("127.0.0.1", 50011), y = at("127.0.0.1", 50012); in(&x, TP_CONNECT, 0, c, sizeof c); ck(node_on(g_ni, 2) && dm_ldn_kick(2), "one of an online room removed"); in(&y, TP_CONNECT, 0, c, sizeof c); ck(node_on(g_ni, 2), "the others of that room may still join"); }
    srand(1); uint8_t junk[2000]; for (int i = 0; i < 200000; i++) { int ty = rand() % 13; size_t n = rand() % 4 ? (size_t)(rand() % 200) : rand() % 2 ? NI_SIZE : (size_t)(rand() % 1500); for (size_t k = 0; k < n; k += 1 + n / 60) junk[k] = (uint8_t)rand(); if (rand() % 2 && n >= 32) memcpy(junk + (ty == TP_CONNECT ? 0 : 0x10), g_ni + 0x10, 16);
        Addr a = rand() % 2 ? pal : rand() % 2 ? host : at("192.168.1.66", 41000 + rand() % 9); in(&a, ty, rand() % 3 ? rand() % 8 : rand() % 256, junk, n); } ck(1, "200000 packets of junk: nothing read or written out of bounds");
    printf("t_zald_hostile: %s\n", bad ? "FAILED" : "all passed"); return bad != 0;
}
