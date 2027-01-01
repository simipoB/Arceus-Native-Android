// hle_zald.c, several "phones" at once: one process each, driven by run_zald.py (a 4-player raid's lobby and traffic, lost packets, an app killed, an online room).
// cc -O1 -I.. -I<dir with game_profile.h> t_zald.c -o t_zald -lpthread
//   T_LOSS=<percent>: packets lost at the sender; T_NONETINFO=1: the host's node lists (TP_NETINFO) are all lost
//   commands "lose <type>": every packet of that type lost from now on (0: none); "delay <ms>": every packet sent that much later (a slow connection)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
static int g_loss, g_nonetinfo, g_lose, g_delay;
static uint64_t t_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000; }
typedef struct Late { struct Late *next; uint64_t due; int fd, fl; size_t n; struct sockaddr_in to; unsigned char b[2048]; } Late;
static Late *g_late, **g_late_end = &g_late; static pthread_mutex_t g_late_mu = PTHREAD_MUTEX_INITIALIZER;
static void *late_main(void *p) { (void)p; for (;;) { usleep(2000); for (;;) { pthread_mutex_lock(&g_late_mu); Late *l = g_late; if (!l || l->due > t_ms()) { pthread_mutex_unlock(&g_late_mu); break; }
    if (!(g_late = l->next)) g_late_end = &g_late; pthread_mutex_unlock(&g_late_mu); (sendto)(l->fd, l->b, l->n, l->fl, (struct sockaddr *)&l->to, sizeof l->to); free(l); } } return NULL; }
static ssize_t t_sendto(int fd, const void *b, size_t n, int fl, const struct sockaddr *to, socklen_t l) {
    const unsigned char *p = b; int air = n >= 12 && !memcmp(p, "ZALD", 4);
    if (air && g_nonetinfo && p[8] == 5) return (ssize_t)n;
    if (air && g_lose && p[8] == g_lose) return (ssize_t)n;
    if (air && g_delay && n <= 2048) { Late *w = calloc(1, sizeof *w); w->due = t_ms() + (uint64_t)g_delay; w->fd = fd; w->fl = fl; w->n = n; memcpy(&w->to, to, sizeof w->to); memcpy(w->b, b, n);
        pthread_mutex_lock(&g_late_mu); *g_late_end = w; g_late_end = &w->next; pthread_mutex_unlock(&g_late_mu); return (ssize_t)n; }
    if (air && g_loss && rand() % 100 < g_loss) return (ssize_t)n;
    return (sendto)(fd, b, n, fl, to, l); }
#define sendto(...) t_sendto(__VA_ARGS__)
#include "../hle_zald.c"
#undef sendto
#ifdef T_OLD   // (the code before 12-24, as a control)
static int zald_others(void) { return 0; } static void dm_ldn_set_peers(const char *p) { g_ntgt = 0; setenv("DM_LDN_PEERS", p, 1); peer_targets(); }
#endif
#include <stdatomic.h>
uint64_t g_t0_ns; static _Atomic int g_ev; void ldn_signal_event(void) { atomic_fetch_add(&g_ev, 1); }
static int g_sock = -1; static _Atomic unsigned g_got[MAXN][2], g_old, g_lat_max;   // from each node: small and large datagrams; those over 1 s old; the oldest (ms)
static void *rx(void *p) { (void)p; static uint8_t b[4096]; struct sockaddr_in f;
    for (;;) { long r = zald_recvfrom(g_sock, b, sizeof b, 0, &f); if (r <= 0) { usleep(20000); if (g_vs[g_sock].down) return NULL; continue; }
        unsigned k = (ntohl(f.sin_addr.s_addr) & 0xFF) - 1; int ok = k < MAXN && ntohs(f.sin_port) == 12345 && b[0] == k && r > 9; for (long i = 9; i < r && ok; i++) ok = b[i] == (uint8_t)(k * 7 + i);
        if (ok) { uint64_t at; memcpy(&at, b + 1, 8); unsigned age = (unsigned)(t_ms() - at); if (age > 1000) atomic_fetch_add(&g_old, 1); if (age > g_lat_max) g_lat_max = age; }
        if (ok) atomic_fetch_add(&g_got[k][r > 1000], 1); else printf("BAD datagram from node %u, %ld bytes\n", k, r); } }
static void *tx(void *p) { (void)p; static uint8_t b[1400]; unsigned n = 0;   // to every other player, 60 times a second; every 15th one large
    while (!g_vs[g_sock].down) { int me = g_node; if (me < 0) break; b[0] = (uint8_t)me; for (int i = 1; i < 1400; i++) b[i] = (uint8_t)(me * 7 + i); uint64_t at = t_ms(); memcpy(b + 1, &at, 8);
        for (int k = 0; k < MAXN; k++) if (k != me && node_on(g_ni, k)) { struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(12345), .sin_addr.s_addr = htonl(VIP_BASE | (unsigned)(k + 1)) };
            zald_sendto(g_sock, b, n % 15 == 14 ? 1400 : 200, &to); }
        n++; usleep(16667); } return NULL; }
int main(int argc, char **argv) {   // commands on stdin, one answer line each
    const char *e; if ((e = getenv("T_LOSS"))) g_loss = atoi(e); if ((e = getenv("T_NONETINFO"))) g_nonetinfo = atoi(e);
    pthread_t lt; pthread_create(&lt, NULL, late_main, NULL);
    srand((unsigned)getpid()); setvbuf(stdout, NULL, _IOLBF, 0); uint8_t uc[0x30] = { 0 }; snprintf((char *)uc, 0x20, "%s", argc > 1 ? argv[1] : "x");
    uint8_t nc[0x20] = { 0 }, sc[0x44] = { 0 }; memcpy(nc, "raidraid", 8); nc[0x12] = 4; sc[2] = 4; memcpy(sc + 4, "pass", 4); char c[256]; static uint8_t out[8 * NI_SIZE];
    while (fgets(c, sizeof c, stdin)) { c[strcspn(c, "\n")] = 0;
        if (!strcmp(c, "init")) printf("%d\n", zald_init());
        else if (!strncmp(c, "peers ", 6)) { dm_ldn_set_peers(c + 6); printf("0\n"); }
        else if (!strcmp(c, "host")) { zald_open_ap(); printf("%u\n", zald_create(nc, sc, uc)); }
        else if (!strcmp(c, "scan")) { int n = 0; if (g_st == ST_INIT) zald_open_sta(); zald_scan(out, &n, 8, NULL); printf("%d\n", n); }
        else if (!strcmp(c, "join")) printf("%u\n", zald_connect(out, sc, uc, 1));
        else if (!strcmp(c, "play")) { g_sock = socket(AF_INET, SOCK_DGRAM, 0); struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(12345) }; int r = zald_bind(g_sock, &a); pthread_t t; pthread_create(&t, NULL, rx, NULL); pthread_create(&t, NULL, tx, NULL); printf("%d\n", r); }
        else if (!strcmp(c, "stat")) { printf("state=%d node=%d players=%d others=%d reason=%d ev=%d old=%u lat=%u got=", g_st, g_node, g_st == ST_AP_CREATED || g_st == ST_CONNECTED ? g_ni[LDN + 0x17] : 0, zald_others(), g_reason, g_ev, g_old, atomic_exchange(&g_lat_max, 0));
            for (int k = 0; k < 4; k++) printf("%u/%u,", g_got[k][0], g_got[k][1]); printf("\n"); }
#ifndef T_OLD
        else if (!strcmp(c, "room")) { char b[2048]; dm_ldn_room(b, sizeof b); for (char *q = b; *q; q++) if (*q == '\n') *q = ';'; else if (*q == '\t') *q = ','; printf("%s\n", b); }
        else if (!strncmp(c, "kick ", 5)) printf("%d\n", dm_ldn_kick(atoi(c + 5)));
        else if (!strncmp(c, "mods ", 5)) { dm_ldn_set_mods(c + 5); printf("0\n"); }
#endif
        else if (!strcmp(c, "disc")) printf("%u\n", zald_disconnect());   // (out of the session, still searching)
        else if (!strcmp(c, "frag")) {   // 7 players' large messages at the same moment, their pieces mixed: how many come out whole
            int whole = 0; static uint8_t pc[4 + FRAG_MAX]; const uint8_t *o;
            for (int round = 1; round <= 50; round++) for (int part = 0; part < 2; part++) for (int k = 0; k < 7; k++) { Addr a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)(1000 + k)) }; uint16_t id = (uint16_t)round;
                memcpy(pc, &id, 2); pc[2] = (uint8_t)part; pc[3] = 2; memset(pc + 4, k * 16 + part, FRAG_MAX); size_t n = frag_add(&a, pc, 4 + (part ? 300 : FRAG_MAX), &o);
                if (n) whole += n == FRAG_MAX + 300 && o[0] == k * 16 && o[FRAG_MAX - 1] == k * 16 && o[FRAG_MAX] == k * 16 + 1; }
            printf("%d\n", whole); }
        else if (!strcmp(c, "close")) printf("%u\n", zald_destroy());
        else if (!strncmp(c, "lose ", 5)) { g_lose = atoi(c + 5); printf("0\n"); }
        else if (!strncmp(c, "delay ", 6)) { g_delay = atoi(c + 6); printf("0\n"); }
        else if (!strcmp(c, "leave")) { zald_fini(); printf("0\n"); }
        else printf("?\n"); }
    return 0; }
