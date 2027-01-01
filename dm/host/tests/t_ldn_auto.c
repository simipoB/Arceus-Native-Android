// hle_ldn.c, Local play's Auto (Sword / Shield): off until Y, on after it, off again later; on in an online room; with nobody to reach the Y-Comm still opens.
// cc -O1 -I.. -I<dir with game_profile.h> t_ldn_auto.c -o t_ldn_auto -lpthread   (in a network namespace without Wi-Fi: unshare -rn)
#include <stdint.h>
#include <time.h>
static int64_t g_skip_ms;   // the clock moved on
static int t_clock(clockid_t c, struct timespec *t) { int r = clock_gettime(c, t); t->tv_sec += g_skip_ms / 1000; return r; }
#define clock_gettime t_clock
#include "../hle_ldn.c"
#undef clock_gettime
static uint64_t g_prog = 0x0100ABF008968000ull; uint64_t dm_program_id(void) { return g_prog; }
static int g_zret, g_zothers;
int zald_wanted(void) { return 1; } int zald_init(void) { return g_zret; } void zald_fini(void) {} int zald_state(void) { return 1; } int zald_reason(void) { return 0; } int zald_in_session(void) { return 0; } int zald_others(void) { return g_zothers; }
#define Z(n, ...) Result n(__VA_ARGS__) { return 0; }
Z(zald_open_ap, void) Z(zald_close_ap, void) Z(zald_create, const uint8_t *a, const uint8_t *b, const uint8_t *c) Z(zald_destroy, void) Z(zald_adv, const void *d, uint64_t n) Z(zald_policy, int p) Z(zald_reject, uint32_t i)
Z(zald_open_sta, void) Z(zald_close_sta, void) Z(zald_scan, uint8_t *o, int *c, int m, const uint8_t *f) Z(zald_connect, const uint8_t *n, const uint8_t *s, const uint8_t *u, int v) Z(zald_disconnect, void)
Z(zald_netinfo, uint8_t *o) Z(zald_ip, uint32_t *a, uint32_t *m) Z(zald_secparam, uint8_t *o) Z(zald_netcfg, uint8_t *o)
int relay_start(void) { return 0; } int relay_active(void) { return 0; } uint32_t relay_vip(void) { return 0; } void relay_on_left(void (*f)(uint32_t)) { (void)f; } int relay_bind(int f, const struct sockaddr_in *a) { return 0; }
long relay_sendto(int f, const void *b, unsigned long n, const struct sockaddr_in *t) { return 0; } long relay_recvfrom(int f, void *b, unsigned long n, int l, struct sockaddr_in *r) { return -2; }
int dm_cheats_enabled(void) { return 0; } int hle_signal_bound_system_event(void *e) { return 0; } void hle_bind_system_event(void *e, int a) {} int64_t dm_rtc_advance_days(int d) { return 0; } void dm_input_press_frames(uint64_t b, uint64_t h, unsigned f) {}
uint64_t g_t0_ns; static int fails;
#define IS(what, c) do { int ok_ = !!(c); printf("%s  %s\n", ok_ ? "ok  " : "FAIL", what); fails += !ok_; } while (0)
static int up(void) { int r = h_ldn_Init() == RES_OK; if (r) h_ldn_Fini(); return r; }
int main(void) {
    unsetenv("DM_LDN"); unsetenv("DM_RELAY_ROOM"); g_skip_ms = 1000000;
    IS("Auto: off before Y", !up() && !dm_ldn_wanted()); dm_ldn_y(); IS("Y: on", up() && dm_ldn_wanted());
    g_skip_ms += 9 * 60000; IS("9 minutes later: still on", up()); g_skip_ms += 2 * 60000; IS("11 minutes later: off", !up());
    dm_ldn_y(); h_ldn_Init(); g_zothers = 1; g_skip_ms += 40 * 60000; IS("others in the session 40 minutes on: still on", dm_ldn_wanted()); h_ldn_Fini(); g_zothers = 0;
    IS("the raid over: the way back into the lobby is open", up()); g_skip_ms += 11 * 60000; IS("and off 11 minutes after it", !up());
    dm_ldn_set_room(1); IS("an online room joined: on without Y", up()); dm_ldn_set_room(0); IS("left: off", !up());
    g_zret = -2; dm_ldn_y(); IS("no network at all: Y still opens local play, on this phone alone", h_ldn_Init() == RES_OK && g_solo && !g_zald && h_ldn_State() == ST_INIT);
    IS("alone: a scan finds nobody, no error", h_ldn_OpenSta() == RES_OK && ({ int n = 9; scan(NULL, &n, 8, NULL) == RES_OK && n == 0; })); h_ldn_Fini();
    g_zret = 0; IS("a network again: the real local play", h_ldn_Init() == RES_OK && g_zald && !g_solo); h_ldn_Fini(); g_zret = -1; IS("a real failure stays one", h_ldn_Init() != RES_OK); g_zret = 0;
    dm_ldn_set_mode("off"); dm_ldn_y(); IS("Off: Y does not turn it on", !up()); dm_ldn_set_mode("1"); IS("On", up()); dm_ldn_set_mode("solo"); IS("Solo", up());
    g_prog = 0x01001F5010DFA000ull; dm_ldn_set_mode(""); dm_ldn_y(); IS("another game: unset is off, as before", !up());
    printf(fails ? "%d FAILED\n" : "all passed\n", fails); return !!fails; }
