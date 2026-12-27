// The on-screen controls: what they look like (front_overlay, drawn by the Vulkan replay over the game, nvn_ovl.h), what touching them does (touch_ui_event), and the
// haptic click of each press (Android's Vibrator through JNI, on a thread of its own so input never waits on it). Proportions and look after LAS Recomp's Android port
// (runtime/ui/touch_controls.mm), in units of the screen height, landscape: glossy bubbles (shadow, dark rim, body, glow, a gloss spot, a bright rim), all the same
// size as on the Switch; a floating stick (a compass ring that rests bottom-left and comes to where the thumb lands in the lower-left part); A B X Y in the Switch's diamond bottom-right;
// L / R round in the top corners; − and + at the top centre; a right stick below-left of the diamond, as on a right Joy-Con (the camera, pushed like the real stick).
// Dragging anywhere else on the right turns the camera too, following the finger:
// the stick is the finger's speed, back to rest as soon as the finger stops. A quick tap is held at least 80 ms (the game reads its input once a frame, every 33 ms);
// touch areas are 1.3 times the drawing; a thumb sliding across the face buttons presses the one under it. Hidden while a controller is used, back on the next touch.
// The layout and drawing parts also build into the Mac Vulkan host (mac_vk_build.sh), whose DM_OVL_SHOT composes them over a game frame to check the look.
#include <stdatomic.h>
#include "dm.h"
#include "game_profile.h"   // DM_GAME_TOUCH_ZLZR (the profile key touch_zlzr)
#if defined(DM_GAME_TOUCH_MENU) && DM_GAME_TOUCH_MENU
#define GESTURES_ON 1   // the throw button and the touch gestures (touch_ui_event): the games with touch menus (Legends: Arceus)
#else
#define GESTURES_ON 0
#endif
#include "dm_input.h"
#include "nvn_ovl.h"
#ifdef __ANDROID__
#include <android/input.h>
#include <android/log.h>
#include <android/native_activity.h>
#include <jni.h>
#endif
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { C_STICK, C_CAM, C_RSTICK, C_A, C_B, C_X, C_Y, C_L, C_R, C_ZL, C_ZR, C_PLUS, C_MINUS, C_UP, C_DOWN, C_LEFT, C_RIGHT, C_THROW, C_MENU, C_BACK, C_SEL, C_LOCK, C_L3, C_R3, NCTL };   // (C_MENU: the ☰ button, the in-game settings; C_BACK: the game's own Back; C_L3 / C_R3: pressing the sticks)
typedef struct { float cx, cy, r; int glyph, shown; uint64_t btn; } ctl;
static ctl g_c[NCTL];
static float g_w, g_h;
static struct { int32_t id; int target; float x0, y0, x, y, lx, ly; double lt, t0; int thr, lp, aim, pm, held_log, lk; float qx, qy; } g_ptr[10];   // (lk: 1 the finger has begun to turn the camera, look_on; 2 it went too far to be a press and hold; qx, qy: where the look was last taken from)
//   // (aim: this finger landed while aiming: its lift throws)
// (pm: this finger was down before the open menu opened: it does nothing in the menu until it lifts; held_log: its long hold was logged)
static int g_aim;   // aiming after a tap on the throw button: ZR held until the throw   // (thr: this finger's swipe became a throw)   // (t0: when the finger landed)   // fingers down: id, what they hold, where, last move (camera)
static uint64_t g_btn; static int32_t g_lx, g_ly, g_rx, g_ry;
static double g_held_until[NCTL];                   // the 80 ms minimum press
static float g_cam_vx, g_cam_vy; static double g_cam_t;   // the camera finger's speed (pixels / s) and when it last moved
static float g_stick_x, g_stick_y, g_knob_x, g_knob_y; static int g_stick_on;
// The controls are laid out in the size they are drawn at (front_overlay: the swapchain's). On a 1440p panel the swapchain is smaller than the window
//   (DM_NR_SC_LIMIT=1080: 2340x1080 on a 3120x1440 window, the display scales it up), while Android's fingers come in window pixels. The two sizes took turns
//   laying the controls out, so a finger was measured against a ring 3/4 its drawn size: full tilt short of the ring and the edge-run Dash firing inside it (the
//   S26+, 12-18: "moving around weird"). Fingers are scaled into the drawn size (g_isx / g_isy), and touch_ui_event lays out in it too
static float g_dw, g_dh, g_isx = 1.0f, g_isy = 1.0f;
#define EV_X(e, k) (AMotionEvent_getX((e), (k)) * g_isx)
#define EV_Y(e, k) (AMotionEvent_getY((e), (k)) * g_isy)
static float g_rknob_x, g_rknob_y; static int g_rstick_on;
static double g_inner_t;   // the last touch of the D-pad or the right stick   // the right stick: its base stays put, the knob follows the thumb
static int g_visible = 1;
static int g_edit;   // the layout editor is on (touch_ui_event, front_overlay)
// Touch gestures in the world (DM_TOUCH_GESTURES=off, Controls -> Touch controls; on by default): a tap = A, quick swipes (up = throw, left / right = L / R, down = X),
//   taps on the HUD's hints, a two-finger tap = B, and the item selector's taps and swipes. Off: the screen only turns the camera and the controls do the rest
//   (players opened menus by accident while turning the camera, Arceus-Native-Android#5). Menus already open still take taps and swipes. -1: not read yet
static int g_field_gest = -1;
static int field_gest(void) { if (g_field_gest < 0) { const char *e = getenv("DM_TOUCH_GESTURES"); g_field_gest = !(e && !strcmp(e, "off")); } return g_field_gest; }
int touch_gestures_on(void) { return field_gest(); }   // (touch_menu.c: with gestures off the menu taps and their scans are off too, Arceus #135)
static double g_touch_t; static double g_two_t, g_tap_mute;   // two-finger tap: when the second finger landed; single taps ignored until g_tap_mute
int touch_menu_active(void);   // touch_menu.c: one of the game's menus shows
int touch_menu_on_move(float x, float y, float w, float h);   // touch_menu.c: the point is on one of a battle's moves (Arceus)
int touch_menu_blocked(void);   // touch_menu.c: a menu that takes no taps shows (Arceus, Menu taps: moves only): no tap, two-finger B or swipe gesture acts on it
void touch_menu_mode(const char *v);   // touch_menu.c: Menu taps (DM_TOUCH_MENU)
int touch_menu_map(void);   // touch_menu.c: the map is open (a drag pans it, a pinch zooms)
int touch_menu_cutscene(void);   // touch_menu.c: no menu and no field HUD (cutscene, dialogue, loading): the controls go, a tap is A
int touch_menu_back_list(float w, float h, float r[4]);   // touch_menu.c: the open list's rectangle on screen (left, top, right, bottom), 0 = none
#if defined(DM_GAME_TOUCH_MENU) && DM_GAME_TOUCH_MENU
enum { GESTURES = 1 };   // tap = A in the world, swipe up = throw: only where menu taps work too (else a tap in a menu would press A on whatever is selected)
#else
enum { GESTURES = 0 };
#endif   // the last touch anywhere: every control fades 3 s after it (they cover the game's own menus and text)
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---------- the player's layout (the in-game editor): position, size and visibility of each control, kept in <files>/touch_layout.txt ----------
// One line per changed control: "<name> <x / width> <y / height> <radius / height> <shown>"; controls without a line keep the default layout
static const char *const CTL_NAME[NCTL] = { "stick", "camera", "rstick", "a", "b", "x", "y", "l", "r", "zl", "zr", "plus", "minus", "up", "down", "left", "right", "throw", "menu", "back", "sel", "lock", "l3", "r3" };
static struct { int set; float fx, fy, fr; int shown; } g_ov[NCTL];
static char g_lay_path[1100]; static int g_lay_loaded;
void touch_ui_set_dir(const char *dir) { snprintf(g_lay_path, sizeof g_lay_path, "%s/touch_layout.txt", dir); g_lay_loaded = 0; }
static void layout_load(void) {
    g_lay_loaded = 1; memset(g_ov, 0, sizeof g_ov); if (!g_lay_path[0]) return;
    FILE *f = fopen(g_lay_path, "r"); char ln[160], nm[32]; float fx, fy, fr; int sh;
    while (f && fgets(ln, sizeof ln, f)) if (sscanf(ln, "%31s %f %f %f %d", nm, &fx, &fy, &fr, &sh) == 5)
        for (int c = 0; c < NCTL; c++) if (!strcmp(nm, CTL_NAME[c])) { g_ov[c].set = 1; g_ov[c].fx = fx; g_ov[c].fy = fy; g_ov[c].fr = fr; g_ov[c].shown = sh; }
    if (f) fclose(f);
}
static void layout_save(void) {
    if (!g_lay_path[0]) return; FILE *f = fopen(g_lay_path, "w"); if (!f) return;
    for (int c = 0; c < NCTL; c++) if (g_ov[c].set) fprintf(f, "%s %.4f %.4f %.4f %d\n", CTL_NAME[c], g_ov[c].fx, g_ov[c].fy, g_ov[c].fr, g_ov[c].shown);
    fclose(f);
}
static void layout_apply(float w, float h) {
    if (!g_lay_loaded) layout_load();
    for (int c = 0; c < NCTL; c++) if (g_ov[c].set && c != C_CAM) { g_c[c].cx = g_ov[c].fx * w; g_c[c].cy = g_ov[c].fy * h; g_c[c].r = g_ov[c].fr * h; g_c[c].shown = g_ov[c].shown; }
}
// Button size (DM_TOUCH_SIZE, Controls -> Touch controls: 80 to 130 %, 100 by default): every control larger or smaller about its own centre, the layout editor's
//   sizes included (touch_layout.txt keeps them at 100 %). 130 at most: A B X Y would touch beyond it. -1: not read yet
static float g_size = -1;
static float size_k(void) { if (g_size < 0) { const char *e = getenv("DM_TOUCH_SIZE"); float v = e ? (float)atof(e) : 100.0f; g_size = (v < 80 || v > 130 ? 100.0f : v) / 100.0f; } return g_size; }
static void sel_to_win(float lx, float ly, float *x, float *y);
// L3 / R3 on screen: an option (DM_TOUCH_L3R3=on, Controls → Touch controls), off by default: Sword and Shield hardly use them. -1: not read yet
// Legends: Arceus's own moves on the existing controls (touch-first games only, GESTURES_ON; the buttons are the game's, from its own help text and HUD guide table):
//   edge-run (DM_TOUCH_EDGE_RUN, on by default): the thumb pushed past the stick's ring (1.25 x its radius) presses the left stick once (Dash, the guide table's
//   DASH prompt), again only after it has come back inside (0.6 x); ride swipe (DM_TOUCH_RIDE_SWIPE, on by default): + acts on release, a sideways swipe on it is
//   D-pad Left / Right (Change Pokémon while riding: the guide table's CHANGE_RIDE), a tap is + (call a ride Pokémon). Off: as before. -1: not read yet
//   Both are Arceus's own: on by default there only, and only there can they be on (12-10: in Sword / Shield the left stick is the whistle, so every push past
//   the ring whistled, and the menu shows the switch for Arceus alone)
#define ARC_MOVES (!strcmp(DM_GAME_ID, "01001F5010DFA000"))
static int g_edge_run = -1, g_ride_swipe = -1;
static int edge_run(void) { if (g_edge_run < 0) { const char *e = getenv("DM_TOUCH_EDGE_RUN"); g_edge_run = ARC_MOVES && GESTURES_ON && !(e && !strcmp(e, "off")); } return g_edge_run; }
static int ride_swipe(void) { if (g_ride_swipe < 0) { const char *e = getenv("DM_TOUCH_RIDE_SWIPE"); g_ride_swipe = ARC_MOVES && GESTURES_ON && !(e && !strcmp(e, "off")); } return g_ride_swipe; }
static int g_l3r3 = -1;
static int l3r3_on(void) { if (g_l3r3 < 0) { const char *e = getenv("DM_TOUCH_L3R3"); g_l3r3 = e && !strcmp(e, "on"); } return g_l3r3; }
// ZL / ZR on screen (DM_TOUCH_ZLZR, Controls -> Touch controls; Galar #356 #410): "" the game's default (profile key touch_zlzr) and the layout editor's choice,
//   "on" shown, "off" hidden, whatever the saved layout says. -2: not read yet
static int g_zlzr = -2;
static int zlzr_pref(void) { if (g_zlzr == -2) { const char *e = getenv("DM_TOUCH_ZLZR"); g_zlzr = e && !strcmp(e, "on") ? 1 : e && !strcmp(e, "off") ? 0 : -1; } return g_zlzr; }
// Floating sticks (DM_TOUCH_STICKS=floating, Controls → Touch controls): the movement stick's base comes to wherever the thumb lands on the left half (below the top
// row), and the right half is the camera alone, by dragging (no right stick on screen). Fixed (default): the sticks where the layout puts them, as on Joy-Cons.
// Asked for by a player whose thumbs kept hitting the game's own touch buttons (the Poké Ball / satchel) around the fixed sticks
static int g_float = -1;
static int float_on(void) { if (g_float < 0) { const char *e = getenv("DM_TOUCH_STICKS"); g_float = e && !strcmp(e, "floating"); } return g_float; }
static void layout(float w, float h) {
    static int init; if (!init++) for (int i = 0; i < 10; i++) g_ptr[i].id = -1;   // no finger down
    if (w == g_w && h == g_h) return;
    g_w = w; g_h = h;
    // the outer controls keep about 0.2 of the height (~290 px on a 1440 px phone) clear of the screen's long edges, where the system's navigation buttons and edge
    // swipes are: with the A button nearer, a thumb on it opened recents
    float s = h, br = 0.074f * s, gap = 0.135f * s, fx = w - 0.40f * s, fy = h - 0.30f * s, sr = 0.064f * s, mr = 0.040f * s;
    g_c[C_A] = (ctl){ fx + gap, fy, br, OVL_G_A, 1, DM_BTN_A };   // the Switch's diamond, all four the same
    g_c[C_B] = (ctl){ fx, fy + gap, br, OVL_G_B, 1, DM_BTN_B };
    g_c[C_X] = (ctl){ fx, fy - gap, br, OVL_G_X, 1, DM_BTN_X };
    g_c[C_Y] = (ctl){ fx - gap, fy, br, OVL_G_Y, 1, DM_BTN_Y };
    g_c[C_L] = (ctl){ 0.25f * s, 0.30f * s, sr, OVL_G_L, 1, DM_BTN_L };
    g_c[C_R] = (ctl){ w - 0.25f * s, 0.30f * s, sr, OVL_G_R, 1, DM_BTN_R };
    // ZL / ZR above L / R where the game uses them (profile key touch_zlzr: Legends: Arceus aims with ZL and throws with ZR); hidden otherwise (Shield)
#if defined(DM_GAME_TOUCH_ZLZR) && DM_GAME_TOUCH_ZLZR
    g_c[C_ZL] = (ctl){ 0.25f * s, 0.11f * s, sr, OVL_G_ZL, 1, DM_BTN_ZL };
    g_c[C_ZR] = (ctl){ w - 0.25f * s, 0.11f * s, sr, OVL_G_ZR, 1, DM_BTN_ZR };
#else
    g_c[C_ZL] = (ctl){ 0.26f * s, 0.10f * s, sr * 0.8f, OVL_G_ZL, 0, DM_BTN_ZL };
    g_c[C_ZR] = (ctl){ w - 0.26f * s, 0.10f * s, sr * 0.8f, OVL_G_ZR, 0, DM_BTN_ZR };
#endif
    g_c[C_MINUS] = (ctl){ w * 0.5f - 0.13f * s, 0.06f * s, mr, OVL_G_MINUS, 1, DM_BTN_MINUS };
    g_c[C_PLUS] = (ctl){ w * 0.5f + 0.13f * s, 0.06f * s, mr, OVL_G_PLUS, 1, DM_BTN_PLUS };
    g_c[C_STICK] = (ctl){ 0.36f * s, h - (GESTURES_ON ? 0.36f : 0.27f) * s, 0.14f * s, OVL_G_NONE, 1, 0 };   // (Legends: Arceus raised it: its ring sat on the bottom edge; the other games keep their released place)
    {   // the D-pad below-right of the left stick, as on a left Joy-Con (bag pockets, menus): four small buttons with a dot towards their direction
        float dx = 0.80f * s, dy = h - 0.19f * s, dg = 0.085f * s, dr = 0.050f * s;
        g_c[C_UP] = (ctl){ dx, dy - dg, dr, OVL_G_NONE, 1, DM_BTN_UP }; g_c[C_DOWN] = (ctl){ dx, dy + dg, dr, OVL_G_NONE, 1, DM_BTN_DOWN };
        g_c[C_LEFT] = (ctl){ dx - dg, dy, dr, OVL_G_NONE, 1, DM_BTN_LEFT }; g_c[C_RIGHT] = (ctl){ dx + dg, dy, dr, OVL_G_NONE, 1, DM_BTN_RIGHT };
    }
    // THROW (Legends: Arceus): a Poké Ball where the right thumb rests, left of A B X Y: a tap starts aiming (ZR held, g_aim) until the aiming finger lifts or the
    // ball is tapped again (the throw); held = ZR too (the finger's drag turns the aim), released = throw
    // (not shown unless DM_TOUCH_BALL=1: the player throws with ZR, as on the console)
    { static int ball = -1; if (ball < 0) { const char *e = getenv("DM_TOUCH_BALL"); ball = e && atoi(e) > 0; }
    g_c[C_THROW] = (ctl){ w - 0.68f * s, h - 0.42f * s, 0.062f * s, OVL_G_NONE, GESTURES_ON && ball, DM_BTN_ZR };   // the size of Naruto Storm's shuriken button; touched over 1.3 times that (hit)
    g_c[C_LOCK] = (ctl){ w - 0.68f * s, h - 0.58f * s, 0.040f * s, OVL_G_NONE, GESTURES_ON && ball, 0 }; }  // lock-on (g_lockon), above the ball
    g_c[C_RSTICK] = (ctl){ w - 0.80f * s, h - 0.19f * s, 0.11f * s, OVL_G_NONE, 1, 0 };
    g_c[C_MENU] = (ctl){ w * 0.5f - 0.24f * s, 0.06f * s, mr, OVL_G_NONE, 1, 0 };   // ☰ just left of −, at the top centre: the settings (front_open_menu); no Switch button
    // L3 / R3 (pressing a stick in, #108): small buttons just above each stick, outside its touch area (1.3 x its radius) and clear of the D-pad and A B X Y on
    //   16:9 to 20:9 screens; hide or move them in the layout editor like any other
    g_c[C_L3] = (ctl){ g_c[C_STICK].cx, g_c[C_STICK].cy - 0.22f * s, 0.05f * s, OVL_G_L3, 1, DM_BTN_LS };
    g_c[C_R3] = (ctl){ g_c[C_RSTICK].cx, g_c[C_RSTICK].cy - 0.21f * s, 0.05f * s, OVL_G_R3, 1, DM_BTN_RS };
    g_c[C_BACK] = (ctl){ 0, 0, 0.024f * s, OVL_G_B, 0, DM_BTN_B };   // drawn as the game's own B prompt (small); touched over 2.5 times that (hit_slack)
    g_c[C_SEL] = (ctl){ 0, 0, 0, OVL_G_NONE, 0, 0 };
    // touch-first games (Legends: Arceus): only the movement stick, − / + and ☰ by default (touch_ui_event's gestures, touch_menu.c); A B X Y above the selector
    if (GESTURES_ON) { float sx, sy; sel_to_win(1695, 780, &sx, &sy); br = 0.062f * s; gap = 0.118f * s; fx = sx; fy = sy - gap - br - 0.01f * s;
        g_c[C_A] = (ctl){ fx + gap, fy, br, OVL_G_A, 1, DM_BTN_A }; g_c[C_B] = (ctl){ fx, fy + gap, br, OVL_G_B, 1, DM_BTN_B };
        g_c[C_X] = (ctl){ fx, fy - gap, br, OVL_G_X, 1, DM_BTN_X }; g_c[C_Y] = (ctl){ fx - gap, fy, br, OVL_G_Y, 1, DM_BTN_Y }; }
    if (!g_rstick_on) { g_rknob_x = g_c[C_RSTICK].cx; g_rknob_y = g_c[C_RSTICK].cy; }
    layout_apply(w, h);
    // L3 / R3 not placed by the player follow their stick where the player put it (they sat above the sticks' default places: with a stick moved, its button stayed behind,
    //   under other controls, Arceus-Native-Android#9)
    if (!g_ov[C_L3].set) { g_c[C_L3].cx = g_c[C_STICK].cx; g_c[C_L3].cy = clampf(g_c[C_STICK].cy - 0.22f * s, g_c[C_L3].r, h - g_c[C_L3].r); }
    if (!g_ov[C_R3].set) { g_c[C_R3].cx = g_c[C_RSTICK].cx; g_c[C_R3].cy = clampf(g_c[C_RSTICK].cy - 0.21f * s, g_c[C_R3].r, h - g_c[C_R3].r); }
    { float k = size_k(); if (k != 1.0f) for (int c = 0; c < NCTL; c++) if (c != C_CAM && c != C_SEL && c != C_BACK) {
        g_c[c].r *= k; g_c[c].cx = clampf(g_c[c].cx, g_c[c].r, w - g_c[c].r); g_c[c].cy = clampf(g_c[c].cy, g_c[c].r, h - g_c[c].r); } }
    if (zlzr_pref() >= 0) g_c[C_ZL].shown = g_c[C_ZR].shown = zlzr_pref();   // (the menu's ZL / ZR choice over the default and the editor's)
    if (!l3r3_on()) g_c[C_L3].shown = g_c[C_R3].shown = 0;   // (an option, off by default: the layout editor's own choice only counts while it is on)
    if (float_on()) g_c[C_RSTICK].shown = 0;   // (floating: the right half drags the camera; R3 stays where the stick was, when L3 / R3 are on: it vanished, Galar #410)
    { int rs_off(void); if (rs_off()) g_c[C_RSTICK].shown = g_c[C_R3].shown = 0; }   // (DM_TOUCH_RSTICK=off: the right stick hidden, whatever the saved layout says)
    if (!g_stick_on) { g_stick_x = g_knob_x = g_c[C_STICK].cx; g_stick_y = g_knob_y = g_c[C_STICK].cy; }
}
// The back button: just under the open list's bottom-left corner (Arceus's four battle moves, a bag pocket), or left of its bottom row when the list reaches the
// bottom edge; shown only while the game has a list open (touch_menu.c), so it never sits over the field. Called with g_mu held, before hit tests and before drawing
static void back_place_locked(void) {
    float r[4], rad = g_c[C_BACK].r, gap = 0.018f * g_h;
    static int own = -1; if (own < 0) own = getenv("DM_TOUCH_BACK_BUTTON") == NULL;   // by default the game's own Back prompt is the button (menu_back); this one only on request
    if (own || !touch_menu_back_list(g_w, g_h, r)) { g_c[C_BACK].shown = 0; return; }
    float x = r[0] + rad, y = r[3] + gap + rad;
    if (y + rad > g_h - 0.02f * g_h) { x = r[0] - gap - rad; y = r[3] - rad; }   // no room below: beside the last item
    g_c[C_BACK].cx = clampf(x, rad, g_w - rad); g_c[C_BACK].cy = clampf(y, rad, g_h - rad); g_c[C_BACK].shown = 1;
}
// The touch camera (Arceus-Native-Android #28): its own sensitivity (DM_TOUCH_CAM_SENS 25-300 %, apart from the right stick's DM_RSTICK_SENS), how it turns
//   (DM_TOUCH_CAMERA: "drag" = the finger's speed, as before; "stick" = a stick under the finger, as the Persona 5 Royal Android port does: where the finger
//   lands is the centre, and held away from it the camera keeps turning, faster the further), and whether the right stick is drawn (DM_TOUCH_RSTICK=off hides it)
static int g_cam_pct = -1, g_cam_stick = -1, g_rs_off = -1;
static int cam_pct(void) { if (g_cam_pct < 0) { const char *e = getenv("DM_TOUCH_CAM_SENS"); int v = e ? atoi(e) : 100; g_cam_pct = v < 25 || v > 300 ? 100 : v; } return g_cam_pct; }
// Direct look (Legends: Arceus, DM_TOUCH_CAMERA empty; "drag" = through the stick as before, "stick"): the finger's movement goes to the game's camera as it is
//   (dm/host/arc_look.c). With it a quick swipe up looks up; it throws no more (the throw button does)
extern int dm_look_ready(void) __attribute__((weak)); extern int dm_look_live(void) __attribute__((weak)); extern void dm_look_add(float x, float y) __attribute__((weak));
static int g_cam_drag = -1;
extern int dm_cam_aim_pct(void) __attribute__((weak)); extern int dm_cam_invert(void) __attribute__((weak));   // (hle_hid.c: the aiming speed and the inverted axes)
static int look_on(void) { if (g_cam_drag < 0) { const char *e = getenv("DM_TOUCH_CAMERA"); g_cam_drag = e && *e; }
    return !g_cam_drag && dm_look_ready && dm_look_live && dm_look_add && dm_look_ready(); }
static int cam_stick(void) { if (g_cam_stick < 0) { const char *e = getenv("DM_TOUCH_CAMERA"); g_cam_stick = e && !strcmp(e, "stick"); } return g_cam_stick; }
int rs_off(void) { if (g_rs_off < 0) { const char *e = getenv("DM_TOUCH_RSTICK"); g_rs_off = e && !strcmp(e, "off"); } return g_rs_off; }
// The on-screen right stick tilts from where the thumb landed, as the left one does, not from its drawn centre: a thumb landing right of the centre turned the
//   camera by itself for as long as it rested there (Galar #467). DM_TOUCH_RSTICK_REL=0: the offset from the drawn centre, as before
static int rs_rel(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_TOUCH_RSTICK_REL"); v = !(e && !strcmp(e, "0")); } return v; }
static int ctl_off(int c) { return ((c == C_L3 || c == C_R3) && !l3r3_on()) || ((c == C_RSTICK || c == C_R3) && rs_off()); }   // left out entirely, the layout editor too
static int hit(int c, float x, float y, float slack) {
    const ctl *k = &g_c[c]; float dx = x - k->cx, dy = y - k->cy, r = k->r * slack;
    return k->shown && dx * dx + dy * dy <= r * r;
}
// The game's item / Pokémon selector (Legends: Arceus field HUD, 1920 x 1080 layout, origin top left, measured from the game's picture): three bubbles in a row,
// the middle one the current item, the X / swap icon above it, the item name below. In window pixels through the same fit the presentation uses (16:9, centred)
enum { SEL_LEFT, SEL_MID, SEL_RIGHT, SEL_SWAP, SEL_ZONE };
// (the picture where the presentation puts it: nvn_ovl.h dm_picture_box, which follows the picture settings)
static void pic_box(float b[4]) { int32_t x[4]; dm_picture_box((int32_t)g_w, (int32_t)g_h, 1920, 1080, x); b[0] = (float)x[0]; b[1] = (float)x[1]; b[2] = x[2] / 1920.0f; b[3] = x[3] / 1080.0f; }
static void sel_to_win(float lx, float ly, float *x, float *y) { float b[4]; pic_box(b); *x = b[0] + lx * b[2]; *y = b[1] + ly * b[3]; }
static int sel_part(float x, float y) {   // which part of the selector a window point is on: SEL_* or -1 (outside its zone)
    float b[4]; pic_box(b); float lx = (x - b[0]) / b[2], ly = (y - b[1]) / b[3];
    if (lx < 1500 || lx > 1890 || ly < 790 || ly > 1040) return -1;
    if (ly < 860 && lx > 1620 && lx < 1730) return SEL_SWAP;
    return lx < 1632 ? SEL_LEFT : lx > 1750 ? SEL_RIGHT : SEL_MID;
}
// The game's own button hints, bottom left of the Legends: Arceus field HUD (same layout space): ▲ the Satchel, ▼ the hint below it, the map with − above them.
// A quick tap on one presses its button (touch_ui_event); they lie in the stick's area, so a drag from them still moves
static uint64_t hud_hint(float x, float y) {
    float b[4]; pic_box(b); float lx = (x - b[0]) / b[2], ly = (y - b[1]) / b[3];
    if (lx < 30 || lx > 180) return 0;
    if (ly >= 760 && ly < 870 && lx < 120) return DM_BTN_MINUS;
    if (ly >= 900 && ly < 975) return DM_BTN_UP;
    if (ly >= 975 && ly < 1055) return DM_BTN_DOWN;
    return 0;
}
// The game's own "Ⓑ Back" prompt, bottom right of its menus (Satchel, Pokédex, Communications; same layout space): a quick tap on it is B while a menu is open
static int menu_back(float x, float y) {
    float b[4]; pic_box(b); float lx = (x - b[0]) / b[2], ly = (y - b[1]) / b[3];
    return lx >= 1800 && ly >= 1010;
}
static int target_at(float x, float y) {
    // a touch right on a button (its drawn size) is that button first: with the picture at 20:9 or filling the screen, the game's selector zone below lies under
    //   A and B (at 16:9 it sits left of them), and their taps went to the selector's gestures instead
    if (GESTURES_ON && field_gest() && !touch_menu_active() && !touch_menu_blocked() && sel_part(x, y) >= 0) { for (int c = C_A; c < NCTL; c++) if (c != C_SEL && hit(c, x, y, 1.0f)) return c; return C_SEL; }   // on the game's selector: its own gestures (touch_ui_event); not over a menu, where its flick up (ZR) would switch the menu's tab
    int menu = GESTURES_ON && touch_menu_active();   // a menu open: every control works as in the field (the ball aside); a touch off them taps the menu's items
    // (on a battle's move, Arceus: the move, not a stick; the right stick lies over the lower moves. The buttons stay theirs: B over the upper moves is Back)
    int mv = menu && touch_menu_on_move(x, y, g_w, g_h);
    if (!mv && hit(C_RSTICK, x, y, menu ? 1.0f : 1.3f)) return C_RSTICK;
    for (int c = C_A; c < NCTL; c++) if (!(menu && (c == C_THROW || c == C_LOCK)) && hit(c, x, y, GESTURES_ON && c == C_BACK ? 2.5f : menu ? 1.0f : 1.3f)) return c;   // thumbs miss: touch areas 1.3 times the drawing (the touch-menu games' small back button 2.5; in menus the drawing, so items beside them stay tappable)
    if (menu) return !mv && hit(C_STICK, x, y, 1.15f) ? C_STICK : C_CAM;   // a menu: the stick on its ring moves the game's cursor as on a Joy-Con; elsewhere items are tapped and lists dragged
    if (float_on() ? x < g_w * 0.5f && y > g_h * 0.16f : x < g_w * 0.42f && y > g_h * 0.30f) return C_STICK;   // (floating: the whole left half below L / ZL)
    // the touch-menu games (GESTURES_ON, profile touch_menu: Legends: Arceus): everything else (the right side, and the top of the left side, where menus put items:
    //   English on the language screen) taps / turns the camera like the right side. The others (Sword / Shield) keep the top left dead, as before
    if (GESTURES_ON || x > g_w * 0.45f) return C_CAM;
    return -1;
}
static int32_t ax(float v) { v = clampf(v, -1, 1); return (int32_t)(v * DM_STICK_MAX); }

#ifdef __ANDROID__
void touch_menu_tap(float x, float y, float w, float h);   // touch_menu.c
void touch_menu_discover_start(void);   // touch_menu.c (DM_TOUCH_DISCOVER, games without touch_menu)
// The BUG CAPTURE button (BugRecorder.java): a red box at the top right, one tap records ten seconds. Not one of the controls: it keeps its place and size, shows with
//   a controller too, and the layout editor leaves it alone. nr_ovl.c draws it and asks here where (rect: x y w h, in the drawn size w x h). Its height is 17.25 / 300 of
//   the picture's, its right edge 28 / 900 of that height from the screen's. A control that is there already (ZR in the games that show it) pushes it to its left
static float g_bug[4]; static double g_bug_t = -1; static int32_t g_bug_id = -1;   // (its touch area, 0..1 of the screen; when it was last drawn; the finger on it)
int touch_ui_bug_place(float w, float h, float aspect, float rect[4]);
int touch_ui_bug_place(float w, float h, float aspect, float rect[4]) {
    if (w <= 0 || h <= 0 || aspect <= 0) return 0;
    float s = clampf(h / 300.0f, 1.5f, 5.0f), k = s / 3.0f, bh = 17.25f * s, bw = bh * aspect, right = w - 28.0f * k, top = 15.0f * s + 24.0f * k, pad = 16.0f * k;
    pthread_mutex_lock(&g_mu);
    if (g_edit) { g_bug_t = -1; pthread_mutex_unlock(&g_mu); return 0; }
    float home = right;
    if (g_w > 0 && g_h > 0) for (int pass = 0; pass < NCTL; pass++) { int moved = 0;
        for (int c = C_A; c < NCTL; c++) { if (!g_c[c].shown || c == C_BACK || c == C_SEL) continue;
            float x = g_c[c].cx * w / g_w, y = g_c[c].cy * h / g_h, r = g_c[c].r * h / g_h, gap = 0.03f * h;
            if (y + r > top && y - r < top + bh && x + r > right - bw - gap && x - r - gap < right) { right = x - r - gap - 1.0f; moved = 1; } }
        if (!moved) break; }
    if (right - bw < 0) right = home;   // (no room left of the controls: over them)
    rect[0] = right - bw; rect[1] = top; rect[2] = bw; rect[3] = bh;
    g_bug[0] = (rect[0] - pad) / w; g_bug[1] = (top - pad) / h; g_bug[2] = (right + pad) / w; g_bug[3] = (top + bh + pad) / h; g_bug_t = now_s();
    pthread_mutex_unlock(&g_mu); return 1;
}
static int bug_hit(float x, float y) {   // (x y as the controls' own; only while it is on the screen)
    if (g_bug_t < 0 || now_s() - g_bug_t > 1.0 || g_w <= 0 || g_h <= 0) return 0;
    x /= g_w; y /= g_h; return x >= g_bug[0] && x <= g_bug[2] && y >= g_bug[1] && y <= g_bug[3];
}
void front_open_menu(int what);   // (2: the BUG CAPTURE button was tapped) android_main.c: the in-game settings (GameMenu.java), 0 = all, 1 = the controller buttons
void touch_menu_scroll(int right, int down);                // touch_menu.c: D-pad steps on the open menu
void touch_menu_back(void);                                  // touch_menu.c: B for the game's own Back prompt, after the taps waiting
void touch_menu_drag_rate(float r);                          // touch_menu.c: a scroll drag on the menu, -1..1 (up the list positive): rows stepped while it lasts
// ---------- haptics ----------
static JavaVM *g_vm; static jobject g_act; static pthread_cond_t g_hcv = PTHREAD_COND_INITIALIZER; static int g_hpend;
// rumble (hle_hid.c dm_rumble): the game's motor strength, handed to GameActivity.rumble on this thread when it changes, and again every 100 ms while it lasts
// (each hand-over is a short pulse, so a rumble the game stops without a zero value ends by itself)
static float g_ramp; static int g_rpend;
static void *haptic_main(void *p) {
    (void)p; JNIEnv *e; if ((*g_vm)->AttachCurrentThread(g_vm, &e, NULL)) return NULL;
    jclass ctx = (*e)->FindClass(e, "android/content/Context"); jmethodID gss = (*e)->GetMethodID(e, ctx, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jstring name = (*e)->NewStringUTF(e, "vibrator"); jobject vib = (*e)->CallObjectMethod(e, g_act, gss, name);
    jclass vc = (*e)->FindClass(e, "android/os/Vibrator"), ec = (*e)->FindClass(e, "android/os/VibrationEffect");
    jmethodID vibrate = vc ? (*e)->GetMethodID(e, vc, "vibrate", "(Landroid/os/VibrationEffect;)V") : NULL;
    jmethodID pre = ec ? (*e)->GetStaticMethodID(e, ec, "createPredefined", "(I)Landroid/os/VibrationEffect;") : NULL;
    if ((*e)->ExceptionCheck(e)) (*e)->ExceptionClear(e);
    jobject click = pre ? (*e)->CallStaticObjectMethod(e, ec, pre, 0 /* EFFECT_CLICK */) : NULL;
    if (click) click = (*e)->NewGlobalRef(e, click);
    if (!vib || !vibrate || !click) { __android_log_print(ANDROID_LOG_WARN, "nxnative", "haptics unavailable"); (*g_vm)->DetachCurrentThread(g_vm); return NULL; }
    vib = (*e)->NewGlobalRef(e, vib);
    jmethodID rumble = (*e)->GetMethodID(e, (*e)->GetObjectClass(e, g_act), "rumble", "(F)V"); if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionClear(e); rumble = NULL; }
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (!g_hpend && !g_rpend) {
            if (g_ramp <= 0) { pthread_cond_wait(&g_hcv, &g_mu); continue; }
            struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 100000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
            if (pthread_cond_timedwait(&g_hcv, &g_mu, &ts) == ETIMEDOUT) g_rpend = 1;
        }
        int tap = g_hpend, rum = g_rpend; float amp = g_ramp; g_hpend = g_rpend = 0; pthread_mutex_unlock(&g_mu);
        if (tap) { (*e)->CallVoidMethod(e, vib, vibrate, click); if ((*e)->ExceptionCheck(e)) (*e)->ExceptionClear(e); }
        if (rum && rumble) { (*e)->CallVoidMethod(e, g_act, rumble, (jfloat)amp); if ((*e)->ExceptionCheck(e)) (*e)->ExceptionClear(e); }
    }
    return NULL;
}
// Controllers: Android's input devices polled once a second (InputDevice.getDeviceIds); a gamepad or joystick that is not virtual and is external connecting hides
// the touch controls, its going shows them again
static void *pad_watch(void *p) {
    (void)p; JNIEnv *e; if ((*g_vm)->AttachCurrentThread(g_vm, &e, NULL)) return NULL;
    jclass dc = (*e)->FindClass(e, "android/view/InputDevice"); if (!dc) { (*e)->ExceptionClear(e); return NULL; }
    jmethodID ids = (*e)->GetStaticMethodID(e, dc, "getDeviceIds", "()[I"), get = (*e)->GetStaticMethodID(e, dc, "getDevice", "(I)Landroid/view/InputDevice;");
    jmethodID src = (*e)->GetMethodID(e, dc, "getSources", "()I"), virt = (*e)->GetMethodID(e, dc, "isVirtual", "()Z"), ext = (*e)->GetMethodID(e, dc, "isExternal", "()Z");
    if ((*e)->ExceptionCheck(e)) (*e)->ExceptionClear(e);
    if (!ids || !get || !src || !virt) return NULL;
    dc = (*e)->NewGlobalRef(e, dc);
    for (int was = -1;; sleep(1)) {
        int n = 0; jintArray a = (*e)->CallStaticObjectMethod(e, dc, ids); if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionClear(e); continue; }
        jsize na = a ? (*e)->GetArrayLength(e, a) : 0; jint *v = a ? (*e)->GetIntArrayElements(e, a, NULL) : NULL;
        for (jsize i = 0; v && i < na; i++) { jobject d = (*e)->CallStaticObjectMethod(e, dc, get, v[i]); if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionClear(e); continue; } if (!d) continue;
            jint so = (*e)->CallIntMethod(e, d, src); jboolean vi = (*e)->CallBooleanMethod(e, d, virt), ex = ext ? (*e)->CallBooleanMethod(e, d, ext) : JNI_TRUE;
            if ((*e)->ExceptionCheck(e)) (*e)->ExceptionClear(e);
            if (!vi && ex && ((so & 0x401) == 0x401 || (so & 0x01000010) == 0x01000010)) n++;   // SOURCE_GAMEPAD / SOURCE_JOYSTICK
            (*e)->DeleteLocalRef(e, d); }
        if (v) (*e)->ReleaseIntArrayElements(e, a, v, JNI_ABORT); if (a) (*e)->DeleteLocalRef(e, a);
        int now = n > 0;
        if (now != was) { pthread_mutex_lock(&g_mu); if (now) g_visible = 0; else if (was == 1) g_visible = 1; pthread_mutex_unlock(&g_mu);
            if (was >= 0 || now) fprintf(stderr, "[touch] %s\n", now ? "controller connected: touch controls hidden (a touch shows them)" : "controller gone: touch controls shown"); }
        was = now;
    }
    return NULL;
}
void touch_ui_init(ANativeActivity *a) {
    g_vm = a->vm; g_act = a->clazz;
    static int once; if (once++) return;   // a second GameActivity in the same process (the first handed over to the setup screen): one haptic thread
    pthread_t t; if (!pthread_create(&t, NULL, haptic_main, NULL)) pthread_detach(t);
    if (!pthread_create(&t, NULL, pad_watch, NULL)) pthread_detach(t);
}
// the click on a press: DM_TOUCH_HAPTIC on / off, or by default as DM_RUMBLE (Off silences it too: the player asked for no vibration, #114). -1: not read yet
static int g_haptic = -1, g_rumble_off = -1;
static int haptic_on(void) {
    if (g_haptic < 0) { const char *h = getenv("DM_TOUCH_HAPTIC"); g_haptic = h && !strcmp(h, "off") ? 0 : h && !strcmp(h, "on") ? 1 : 2; }
    if (g_rumble_off < 0) { const char *r = getenv("DM_RUMBLE"); g_rumble_off = r && !strcmp(r, "off"); }
    return g_haptic == 1 || (g_haptic == 2 && !g_rumble_off);
}
void touch_ui_haptic_setting(const char *key, const char *value) {   // (touch_ui_setting, under g_mu)
    if (!strcmp(key, "DM_TOUCH_HAPTIC")) g_haptic = value && !strcmp(value, "off") ? 0 : value && !strcmp(value, "on") ? 1 : 2;
    else if (!strcmp(key, "DM_RUMBLE")) g_rumble_off = value && !strcmp(value, "off");
}
static void click_locked(void) { if (!haptic_on()) return; g_hpend = 1; pthread_cond_signal(&g_hcv); }   // callers hold g_mu
void dm_rumble(float left, float right) {   // hle_hid.c: the game's two motors; one strength for the one motor Android drives
    float a = left > right ? left : right;
    pthread_mutex_lock(&g_mu);
    if ((a > 0) != (g_ramp > 0) || fabsf(a - g_ramp) > 0.04f) { g_ramp = a; g_rpend = 1; pthread_cond_signal(&g_hcv); }
    pthread_mutex_unlock(&g_mu);
}
#endif
#ifdef __ANDROID__

// ---------- touch ----------
// Aiming from the ball locks on too (ZL held with ZR, as both triggers on the Switch: the camera turns to the Pokémon ahead and the throw goes to it); a drag still moves the aim
// (the game moves the lock to the next Pokémon on a flick). DM_TOUCH_AIM_LOCK=0: ZR alone. While aiming the finger turns the camera at AIM_FINE of its usual speed
static int aim_lock(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_TOUCH_AIM_LOCK"); v = !(e && !strcmp(e, "0")); } return v; }
enum { AIM_FINE_PCT = 45 };
static double g_lock_until;   // after a throw from the ball the lock-on stays a quarter second, so the ball leaves while still locked
// The ball as Naruto Storm's shuriken button: a tap throws at once at the Pokémon ahead (ZL locks on, ZR a moment later presses and releases: the throw), no aiming;
// held past QUICK_S it aims (ZL + ZR held, the finger's drag turns the aim finely), and lifting it throws. The lock-on button keeps ZL held (the camera on the Pokémon,
// as Storm's fight camera) until tapped again; a tap on the ball then throws straight at it
#define QUICK_S 0.22
static double g_qt0 = -1;   // a quick throw's start (recompute_locked plays it out)
static int g_lockon;        // the lock-on button is on
static float g_pinch_d0;   // the map: the two fingers' distance at the last zoom step   // after a throw from the ball the lock-on stays a quarter second, so the ball leaves while still locked
static void recompute_locked(void) {
    uint64_t b = 0; float lx = 0, ly = 0, rx = 0, ry = 0; int stick = 0, rstick = 0; double t = now_s();
    int menu = GESTURES_ON && touch_menu_active();   // a menu open: fingers tap and swipe its lists (touch_ui_event), the stick and the camera stay still
    int map = menu && touch_menu_map();   // the map: a finger drags it (the left stick at the finger's speed, the content following the finger), two pinch it (ZL / ZR)
    // Fingers already down when a menu opens (the thumb turning the camera or on the stick while the other pressed X / +) do nothing in it until they lift. They
    //   kept the place they landed in the field, so the menu read a camera drag as a scroll drag far past its dead zone and ran through the Pokédex / Satchel
    //   by itself, and a thumb resting on the stick moved its cursor (Arceus-Native-Android#7 / #12, with the touch gestures off too). Buttons held stay held
    { static int was; if (menu && !was) for (int i = 0; i < 10; i++) if (g_ptr[i].id >= 0 && g_ptr[i].target < C_A) { g_ptr[i].pm = 1; fprintf(stderr, "[touch] a menu opened under a finger (%s): it is ignored there until it lifts\n", g_ptr[i].target == C_STICK ? "stick" : g_ptr[i].target == C_CAM ? "camera" : "right stick"); }
      if (!menu) for (int i = 0; i < 10; i++) g_ptr[i].pm = 0;
      was = menu; }
    for (int i = 0; i < 10; i++) {
        if (g_ptr[i].id < 0 || g_ptr[i].pm) continue;
        int c = g_ptr[i].target;
        if (c == C_STICK) { float r = g_c[C_STICK].r, dx = g_ptr[i].x - g_stick_x, dy = g_ptr[i].y - g_stick_y, d = sqrtf(dx * dx + dy * dy);
            if (edge_run() && !menu) { static int edge;   // past the ring: one press of the left stick (Dash); re-armed once the thumb is back inside
                if (d > 1.25f * r) { if (!edge) { edge = 1; dm_input_press_frames(DM_BTN_LS, 90000000ull, 2); click_locked(); static int n; if (n++ < 10) fprintf(stderr, "[touch] edge-run: dash\n"); } }
                else if (d < 0.6f * r) edge = 0; }
            if (d > r) { dx *= r / d; dy *= r / d; }
            float nx = dx / r, ny = -dy / r; if (nx * nx + ny * ny < 0.12f * 0.12f) nx = ny = 0;   // dead zone
            lx = nx; ly = ny; stick = 1; g_knob_x = g_stick_x + dx; g_knob_y = g_stick_y + dy; }
        else if (c == C_RSTICK) { const ctl *k = &g_c[C_RSTICK]; float r = k->r, bx = rs_rel() ? g_ptr[i].x0 : k->cx, by = rs_rel() ? g_ptr[i].y0 : k->cy;
            float dx = g_ptr[i].x - bx, dy = g_ptr[i].y - by, d = sqrtf(dx * dx + dy * dy);
            if (d > r) { dx *= r / d; dy *= r / d; }
            float nx = dx / r, ny = -dy / r; if (nx * nx + ny * ny < 0.12f * 0.12f) nx = ny = 0;
            rx = nx; ry = ny; rstick = 1; g_rknob_x = k->cx + dx; g_rknob_y = k->cy + dy; }
        else if (c == C_THROW) { if (t - g_ptr[i].t0 >= QUICK_S) b |= DM_BTN_ZR | (aim_lock() ? DM_BTN_ZL : 0); }   // held: aiming (a tap is the quick throw, on release)
        else if (c == C_PLUS && ride_swipe()) {}   // (+ acts on release: touch_ui_event)
        else if (c >= C_A) b |= g_c[c].btn;
    }
    for (int c = C_A; c < NCTL; c++) if (c != C_THROW && t < g_held_until[c]) b |= g_c[c].btn;
    if (g_qt0 >= 0) { double q = t - g_qt0;   // the quick throw: ZL 0 – 0.5 s, ZR 0.12 – 0.26 s (pressed and let go: thrown at what ZL locked)
        if (q < 0.5) b |= DM_BTN_ZL; if (q >= 0.12 && q < 0.26) b |= DM_BTN_ZR; if (q >= 0.5) g_qt0 = -1; }
    if (g_lockon && (menu || (GESTURES_ON && touch_menu_cutscene()))) g_lockon = 0;   // a menu or a cutscene ends the lock
    if (g_lockon) b |= DM_BTN_ZL;
    for (int i = 0; i < 10; i++) if (g_ptr[i].id >= 0 && g_ptr[i].thr) b |= DM_BTN_ZR;
    if (g_aim && (menu || (GESTURES_ON && touch_menu_cutscene()))) g_aim = 0;   // a menu opened or a cutscene began: no aiming
    if (g_aim) b |= DM_BTN_ZR | (aim_lock() ? DM_BTN_ZL : 0);   // aiming: the throw held, and the lock-on (aim_lock)
    if (t < g_lock_until && aim_lock()) b |= DM_BTN_ZL;
    for (int i = 0; i < 10; i++) if (GESTURES_ON && !cam_stick() && g_ptr[i].id >= 0 && g_ptr[i].target == C_CAM && !g_ptr[i].thr && !g_ptr[i].aim && !(g_ptr[i].lk > 1 && look_on()) && !touch_menu_active() && t - g_ptr[i].t0 > 0.32 &&
                                     fabsf(g_ptr[i].x - g_ptr[i].x0) < g_h * 0.04f && fabsf(g_ptr[i].y - g_ptr[i].y0) < g_h * 0.04f) { if (!g_ptr[i].lp) fprintf(stderr, "[touch] lock on\n"); g_ptr[i].lp = 1; b |= DM_BTN_ZL; }   // press and hold: ZL (lock on)
    for (int i = 0; i < 10; i++) if (g_ptr[i].id >= 0 && g_ptr[i].lp) b |= DM_BTN_ZL;   // a throw swipe holds ZR (aim) until the finger lifts (throw)
    if (rstick || (b & (DM_BTN_UP | DM_BTN_DOWN | DM_BTN_LEFT | DM_BTN_RIGHT))) g_inner_t = t;   // held: stays clear
    g_rstick_on = rstick; if (!rstick) { g_rknob_x = g_c[C_RSTICK].cx; g_rknob_y = g_c[C_RSTICK].cy; }
    if (!stick) { g_stick_on = 0; g_stick_x = g_knob_x = g_c[C_STICK].cx; g_stick_y = g_knob_y = g_c[C_STICK].cy; }
    // the camera: the finger's speed, full turn at about a screen height per 0.6 s, at rest within 60 ms of the finger stopping
    float vmax = g_h / 0.6f * 100.0f / (float)cam_pct(); if (t - g_cam_t > 0.06 || (menu && !map)) g_cam_vx = g_cam_vy = 0;   // (the touch camera's own sensitivity: full turn with a slower drag above 100 %)
    { int aiming = g_aim; for (int i = 0; i < 10; i++) if (g_ptr[i].id >= 0 && (g_ptr[i].thr || g_ptr[i].lp || g_ptr[i].target == C_THROW)) aiming = 1;
      if (aiming) vmax *= 100.0f / AIM_FINE_PCT; }   // aiming / locked on: finer (the same drag turns less)
    // a drag up / down on an open menu (outside the controls) scrolls its list while the finger stays down, faster the further it is from where it landed (past
    // a dead zone; full speed at a fifth of the screen height); finger up = further down the list (touch_menu.c steps the selection, stopping at the list's ends)
    float mry = 0; int mscroll = 0;
    for (int i = 0; i < 10; i++) if (GESTURES && menu && !map && g_ptr[i].id >= 0 && !g_ptr[i].pm && g_ptr[i].target == C_CAM) {   // (the stick's finger moves the stick)
        float dx = g_ptr[i].x - g_ptr[i].x0, dy = g_ptr[i].y - g_ptr[i].y0, dz = g_h * 0.04f;
        if (fabsf(dy) < dz || fabsf(dy) < fabsf(dx)) continue;
        float v = (fabsf(dy) - dz) / (g_h * 0.2f); if (v > 1) v = 1; if (v < 0.3f) v = 0.3f;   // (the game ignores a slight tilt)
        mry = dy < 0 ? -v : v; mscroll = 1; }
    touch_menu_drag_rate(mscroll ? mry : 0);   // (touch_menu.c steps the list; taps wait for the drag to end)
    if (map) {   // one finger on the map: it follows the finger (full stick at half the screen height a second); two: a pinch, steps of an eighth of their distance
        int nf = 0, f[2] = { -1, -1 }; for (int i = 0; i < 10; i++) if (g_ptr[i].id >= 0 && !g_ptr[i].pm && g_ptr[i].target == C_CAM) { if (nf < 2) f[nf] = i; nf++; }
        if (nf == 1 && !stick) { float vm = g_h / 0.5f; lx = clampf(-g_cam_vx / vm, -1, 1); ly = clampf(g_cam_vy / vm, -1, 1); }
        if (nf == 2) { float d = hypotf(g_ptr[f[0]].x - g_ptr[f[1]].x, g_ptr[f[0]].y - g_ptr[f[1]].y);
            if (g_pinch_d0 <= 0) g_pinch_d0 = d;
            else if (d > g_pinch_d0 * 1.125f || d < g_pinch_d0 / 1.125f) { uint64_t zb = d > g_pinch_d0 ? DM_BTN_ZR : DM_BTN_ZL; g_pinch_d0 = d;
                dm_input_press_frames(zb, 90000000ull, 2); click_locked(); static int nz; if (nz++ < 10) fprintf(stderr, "[touch] map pinch: %s\n", zb == DM_BTN_ZR ? "zoom in" : "zoom out"); }
            g_cam_vx = g_cam_vy = 0; }
        else g_pinch_d0 = 0;
    }
    g_btn = b; g_lx = ax(lx); g_ly = ax(ly);
    { extern _Atomic int dm_touch_cam_own __attribute__((weak)); if (&dm_touch_cam_own) atomic_store(&dm_touch_cam_own, GESTURES_ON && !rstick && !map); }   // (hle_hid.c: Legends: Arceus's touch camera has its own sensitivity, DM_TOUCH_CAM_SENS, so the right stick's is not applied again; the other games' menus have no such slider, and their touch camera follows Camera sensitivity, DM_RSTICK_SENS, as released: Galar #2)
    if (map) { g_rx = rstick ? ax(rx) : 0; g_ry = rstick ? ax(ry) : 0; }   // (the map's right stick is its own: no camera drag)
    else if (rstick) { g_rx = ax(rx); g_ry = ax(ry); }
    else if (cam_stick()) {   // a stick under the finger: its offset from where it landed, full at 12 % of the screen height (less at a higher sensitivity), a small dead zone
        float sx = 0, sy = 0;
        if (!menu) for (int i = 0; i < 10; i++) if (g_ptr[i].id >= 0 && !g_ptr[i].pm && g_ptr[i].target == C_CAM && !g_ptr[i].thr) {
            float r = g_h * 0.12f * 100.0f / (float)cam_pct(), dx = (g_ptr[i].x - g_ptr[i].x0) / r, dy = (g_ptr[i].y - g_ptr[i].y0) / r, m = sqrtf(dx * dx + dy * dy);
            if (m > 0.08f) { float k = fminf(1.0f, (m - 0.08f) / 0.92f) / m; sx = dx * k; sy = -dy * k; }
            break; }
        if (g_aim) { sx *= AIM_FINE_PCT / 100.0f; sy *= AIM_FINE_PCT / 100.0f; }
        g_rx = ax(sx); g_ry = ax(sy); }
    else if (!GESTURES_ON) { g_rx = ax(g_cam_vx / vmax); g_ry = ax(-g_cam_vy / vmax); }   // Sword / Shield, Scarlet / Violet: the finger's speed straight to the stick, as released
    else if (look_on() && dm_look_live()) g_rx = g_ry = 0;   // the camera takes the movement itself (the MOVE event): no stick
    else { static float ex, ey; static double et; double dt = et > 0 ? t - et : 0; et = t;   // Legends: Arceus: the finger's speed followed over 70 ms
        float k = dt > 0 ? 1.0f - expf(-(float)dt / 0.07f) : 1.0f, tx = g_cam_vx / vmax, ty = -g_cam_vy / vmax;
        ex += (tx - ex) * k; ey += (ty - ey) * k; if (fabsf(ex) < 0.01f && tx == 0) ex = 0; if (fabsf(ey) < 0.01f && ty == 0) ey = 0;
        g_rx = ax(ex); g_ry = ax(ey); }
}
// ---------- the layout editor: hold − for 2 s to enter; drag a control to move it, pinch on it to resize it, double-tap it to hide / show it;
// hold + for 2 s to go back to the default layout; hold − for 2 s again to save and leave. The game gets no input meanwhile ----------
static double g_edit_hold_t;   // (g_edit_hold_t: when the hold that toggles the editor started)
static struct { int32_t id; int c; float ox, oy, x0, y0, x, y; double t0; int mv; } g_ep[10];   // (x y: where the finger is now; mv: the finger moved from where it landed: dragging, not a hold)
static struct { int c, active; float d0, r0; } g_pinch;
// The control last touched in the editor (a yellow-white ring): a pinch with two fingers anywhere on the screen sizes it. A pinch had to start with both fingers
//   on the control itself, which small ones (− + ☰, L3 / R3) do not leave room for; and a finger resting on + for 2 s resets the whole layout
static int g_sel = -1;
static int g_last_tap_c = -1; static double g_last_tap_t;
static int edit_hit(float x, float y) {   // the smallest control under the finger: a shown one first, else a hidden one (a double tap shows it: ZL / ZR in Sword /
    //   Shield are hidden by default and could not be brought back, Galar #410)
    for (int pass = 0; pass < 2; pass++) { int best = -1; float br = 1e9f;
        for (int c = 0; c < NCTL; c++) { if (c == C_CAM || ctl_off(c)) continue;
            if (c == C_BACK || c == C_SEL) continue;   // (placed by the game's own list / HUD: not the player's to move)
            int shown = g_c[c].shown || g_ov[c].set || c == C_STICK; if (pass == 0 ? !shown : shown) continue;
            float dx = x - g_c[c].cx, dy = y - g_c[c].cy, r = g_c[c].r * 1.2f; if (dx * dx + dy * dy <= r * r && g_c[c].r < br) { br = g_c[c].r; best = c; } }
        if (best >= 0) return best; }
    return -1;
}
static void edit_store(int c) { g_ov[c].set = 1; g_ov[c].fx = g_c[c].cx / g_w; g_ov[c].fy = g_c[c].cy / g_h; g_ov[c].fr = g_c[c].r / size_k() / g_h; g_ov[c].shown = g_c[c].shown; }
static void edit_event(const AInputEvent *e) {
    int32_t act = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    size_t idx = (size_t)((AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
    if (act == AMOTION_EVENT_ACTION_CANCEL) { for (int i = 0; i < 10; i++) g_ep[i].id = -1; g_pinch.active = 0; return; }
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        size_t k = act == AMOTION_EVENT_ACTION_DOWN ? 0 : idx; float x = EV_X(e, k), y = EV_Y(e, k);
        if (act == AMOTION_EVENT_ACTION_DOWN) { for (int i = 0; i < 10; i++) g_ep[i].id = -1; g_pinch.active = 0; }
        int c = edit_hit(x, y);
        if (!g_pinch.active) for (int i = 0; i < 10; i++) if (g_ep[i].id >= 0) {   // a second finger, anywhere: pinch the first finger's control, else the one last touched
            int pc = g_ep[i].c >= 0 ? g_ep[i].c : g_sel; if (pc < 0) break;
            float dx = x - g_ep[i].x, dy = y - g_ep[i].y; g_pinch.c = pc; g_pinch.active = 1; g_pinch.d0 = sqrtf(dx * dx + dy * dy) + 1; g_pinch.r0 = g_c[pc].r;
            g_ep[i].c = pc; c = pc; g_sel = pc; break; }
        if (!g_pinch.active && c >= 0) g_sel = c;
        for (int i = 0; i < 10; i++) if (g_ep[i].id < 0) { g_ep[i].id = AMotionEvent_getPointerId(e, k); g_ep[i].c = c; g_ep[i].x0 = g_ep[i].x = x; g_ep[i].y0 = g_ep[i].y = y; g_ep[i].t0 = now_s(); g_ep[i].mv = 0;
            g_ep[i].ox = c >= 0 ? g_c[c].cx - x : 0; g_ep[i].oy = c >= 0 ? g_c[c].cy - y : 0; break; }
    } else if (act == AMOTION_EVENT_ACTION_MOVE) {
        float px[10], py[10]; int n = 0;
        for (size_t k = 0; k < AMotionEvent_getPointerCount(e); k++) { int32_t id = AMotionEvent_getPointerId(e, k); float x = EV_X(e, k), y = EV_Y(e, k);
            for (int i = 0; i < 10; i++) if (g_ep[i].id == id) { g_ep[i].x = x; g_ep[i].y = y; }
            for (int i = 0; i < 10; i++) if (g_ep[i].id == id && g_ep[i].c >= 0) {
                if (fabsf(x - g_ep[i].x0) > g_h * 0.03f || fabsf(y - g_ep[i].y0) > g_h * 0.03f) g_ep[i].mv = 1;
                if (g_pinch.active && g_pinch.c == g_ep[i].c) { if (n < 10) { px[n] = x; py[n] = y; n++; } }
                else { int c = g_ep[i].c; g_c[c].cx = clampf(x + g_ep[i].ox, g_c[c].r, g_w - g_c[c].r); g_c[c].cy = clampf(y + g_ep[i].oy, g_c[c].r, g_h - g_c[c].r); edit_store(c); } } }
        if (g_pinch.active && n >= 2) { float dx = px[0] - px[1], dy = py[0] - py[1]; int c = g_pinch.c;
            g_c[c].r = clampf(g_pinch.r0 * (sqrtf(dx * dx + dy * dy) + 1) / g_pinch.d0, g_h * 0.025f, g_h * 0.25f); edit_store(c); }
    } else if (act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP) {
        int32_t id = AMotionEvent_getPointerId(e, act == AMOTION_EVENT_ACTION_UP ? 0 : idx); double t = now_s();
        for (int i = 0; i < 10; i++) if (g_ep[i].id == id) { int c = g_ep[i].c;
            float mx = EV_X(e, act == AMOTION_EVENT_ACTION_UP ? 0 : idx) - g_ep[i].x0, my = EV_Y(e, act == AMOTION_EVENT_ACTION_UP ? 0 : idx) - g_ep[i].y0;
            if (c >= 0 && t - g_ep[i].t0 < 0.3 && mx * mx + my * my < g_h * g_h * 0.0004f) {   // a tap: a double tap toggles the control
                if (g_last_tap_c == c && t - g_last_tap_t < 0.4 && c != C_PLUS && c != C_MINUS && c != C_MENU) { g_c[c].shown = !g_c[c].shown; edit_store(c); g_last_tap_c = -1; click_locked(); }
                else { g_last_tap_c = c; g_last_tap_t = t; } }
            if (g_pinch.active && g_pinch.c == c) { g_pinch.active = 0;   // (the finger left behind lets go of it: no jump to where it rests)
                for (int j = 0; j < 10; j++) if (j != i && g_ep[j].id >= 0 && g_ep[j].c == c) g_ep[j].c = -1; }
            g_ep[i].id = -1; }
        layout_save();   // (each lift: closing the app keeps the edit, #200)
    }
}
// Android's Back while the layout editor is open (android_main.c): saved and left, as holding − does (Galar-Native-Android #200: no way out was found)
int touch_ui_edit_back(void) {
    pthread_mutex_lock(&g_mu); int was = g_edit;
    if (g_edit) { layout_save(); g_edit = 0; for (int i = 0; i < 10; i++) g_ep[i].id = -1; fprintf(stderr, "[touch] layout saved (Back): %s\n", g_lay_path); }
    pthread_mutex_unlock(&g_mu); return was;
}
// the 2-second holds, checked once a frame (a finger held still sends no events): − toggles the editor (saving on the way out), + and − held together in the
//   editor reset the layout. Only fingers held still count: + alone used to reset it, so dragging + to a new place for 2 s threw the whole layout away
//   (Arceus-Native-Android#17); a held − with + down too waits for the reset instead of leaving the editor
static void edit_holds_locked(void) {
    double t = now_s(); int minus = 0, plus = 0;
    if (g_edit) { for (int i = 0; i < 10; i++) if (g_ep[i].id >= 0 && !g_ep[i].mv && !g_pinch.active) { if (g_ep[i].c == C_MINUS) minus = 1; if (g_ep[i].c == C_PLUS) plus = 1; } }
    else for (int i = 0; i < 10; i++) if (g_ptr[i].id >= 0 && g_ptr[i].target == C_MINUS) minus = 1;
    if (g_edit && plus && !minus) { g_edit_hold_t = 0; return; }   // + alone: nothing (it is being placed)
    if (!minus && !plus) { g_edit_hold_t = 0; return; }
    if (!g_edit_hold_t) { g_edit_hold_t = t; return; }
    if (t - g_edit_hold_t < 2.0) return;
    g_edit_hold_t = 1e18;   // fired: nothing more until the finger lifts
    if (plus && g_edit) { memset(g_ov, 0, sizeof g_ov); remove(g_lay_path); g_w = g_h = 0; click_locked(); fprintf(stderr, "[touch] layout reset to the default\n"); return; }
    if (g_edit) { layout_save(); g_edit = 0; for (int i = 0; i < 10; i++) g_ep[i].id = -1; fprintf(stderr, "[touch] layout saved: %s\n", g_lay_path); }
    else { g_edit = 1; for (int i = 0; i < 10; i++) { if (g_ptr[i].id >= 0) { g_ep[0].id = g_ptr[i].id; g_ep[0].c = C_MINUS; g_ep[0].t0 = t; } g_ptr[i].id = -1; }
           g_btn = 0; g_lx = g_ly = g_rx = g_ry = 0; dm_input_set(0, 0, 0, 0, 0); fprintf(stderr, "[touch] layout editor on\n"); }
    click_locked();
}
// Returns the touch buttons and sticks (for the host's touch source) after this event
void touch_ui_event(const AInputEvent *e, float w, float h, uint64_t *btn, int32_t s[4]) {
    touch_menu_discover_start();   // (once; nothing unless DM_TOUCH_DISCOVER=1)
    pthread_mutex_lock(&g_mu);
    g_isx = g_isy = 1.0f;   // (the drawn size once known and of the window's shape: fingers scaled into it)
    if (g_dw > 0 && g_dh > 0 && w > 0 && h > 0 && fabsf(g_dw / g_dh - w / h) < 0.02f * (w / h)) { g_isx = g_dw / w; g_isy = g_dh / h; w = g_dw; h = g_dh; }
    layout(w, h); back_place_locked(); g_visible = 1; g_touch_t = now_s();
    if (g_edit) { edit_event(e); *btn = 0; s[0] = s[1] = s[2] = s[3] = 0; pthread_mutex_unlock(&g_mu); return; }
    int32_t act = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    size_t idx = (size_t)((AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
    uint64_t before = g_btn;
    if (act == AMOTION_EVENT_ACTION_CANCEL) { g_bug_id = -1; for (int i = 0; i < 10; i++) g_ptr[i].id = -1; }
    else if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        size_t k = act == AMOTION_EVENT_ACTION_DOWN ? 0 : idx; float x = EV_X(e, k), y = EV_Y(e, k);
        if (act == AMOTION_EVENT_ACTION_DOWN) for (int i = 0; i < 10; i++) g_ptr[i].id = -1;
        int t = target_at(x, y);
        if (act == AMOTION_EVENT_ACTION_DOWN) g_bug_id = -1;
        if (bug_hit(x, y)) { g_bug_id = AMotionEvent_getPointerId(e, k); t = -1; }   // (this finger holds nothing of the game)
        if (t >= 0) for (int i = 0; i < 10; i++) if (g_ptr[i].id < 0) {
            if (t == C_STICK || t == C_CAM) for (int j = 0; j < 10; j++) if (g_ptr[j].id >= 0 && (g_ptr[j].target == C_STICK || g_ptr[j].target == C_CAM) && now_s() - g_ptr[j].t0 < 0.25) g_two_t = now_s();
            g_ptr[i].thr = g_ptr[i].lp = g_ptr[i].pm = g_ptr[i].held_log = g_ptr[i].lk = 0; g_ptr[i].aim = g_aim && (t == C_RSTICK || t == C_CAM); g_ptr[i].id = AMotionEvent_getPointerId(e, k); g_ptr[i].target = t; g_ptr[i].x0 = g_ptr[i].x = g_ptr[i].lx = x; g_ptr[i].y0 = g_ptr[i].y = g_ptr[i].ly = y; g_ptr[i].lt = g_ptr[i].t0 = now_s();
            if (t >= C_A && t != C_THROW && t != C_LOCK && !(t == C_PLUS && ride_swipe())) g_held_until[t] = now_s() + 0.08;
            if (t == C_LOCK) { g_lockon = !g_lockon; fprintf(stderr, "[touch] lock-on %s\n", g_lockon ? "on" : "off"); }
            if (t == C_RSTICK || (t >= C_UP && t <= C_RIGHT)) g_inner_t = now_s();
            if (t == C_STICK) { float r = g_c[C_STICK].r; g_stick_on = 1;   // the base comes to the thumb, kept on screen
                if (float_on()) { g_stick_x = clampf(x, r, g_w - r); g_stick_y = clampf(y, r, g_h - r); }   // floating: the base under the thumb, untilted
                else { g_stick_x = g_c[C_STICK].cx; g_stick_y = g_c[C_STICK].cy; } }   // fixed, as on a Joy-Con: the thumb's offset from the base is the tilt
            break; }
    } else if (act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP) {
        int32_t id = AMotionEvent_getPointerId(e, act == AMOTION_EVENT_ACTION_UP ? 0 : idx);
        if (id == g_bug_id) { size_t k = act == AMOTION_EVENT_ACTION_UP ? 0 : idx; g_bug_id = -1; if (bug_hit(EV_X(e, k), EV_Y(e, k))) { click_locked(); front_open_menu(2); } }
        // aiming (a tap on the throw button): the aiming finger's lift (right stick or camera side) throws, as does a second tap on the ball; a first tap starts it
        for (int i = 0; i < 10; i++) if (g_ptr[i].id == id && g_ptr[i].aim) {
            int aimed = now_s() - g_ptr[i].t0 > 0.12 || fabsf(g_ptr[i].x - g_ptr[i].x0) > g_h * 0.02f || fabsf(g_ptr[i].y - g_ptr[i].y0) > g_h * 0.02f;
            if (aimed) { g_aim = 0; g_lock_until = now_s() + 0.25; g_cam_vx = g_cam_vy = 0; g_ptr[i].id = -1; fprintf(stderr, "[touch] throw\n"); }
            else g_ptr[i].aim = 0; }   // a brush: still aiming
        for (int i = 0; i < 10; i++) if (g_ptr[i].id == id && g_ptr[i].target == C_PLUS && ride_swipe()) {   // + on release: a sideways swipe changes the ride Pokémon
            float dx = g_ptr[i].x - g_ptr[i].x0, dy = g_ptr[i].y - g_ptr[i].y0; int sw = fabsf(dx) > g_h * 0.05f && fabsf(dx) > fabsf(dy);
            uint64_t pb = sw ? (dx > 0 ? DM_BTN_RIGHT : DM_BTN_LEFT) : DM_BTN_PLUS;
            dm_input_press_frames(pb, 90000000ull, 2); click_locked();
            fprintf(stderr, "[touch] %s\n", !sw ? "+ (ride)" : dx > 0 ? "ride: next Pokemon (Right)" : "ride: previous Pokemon (Left)"); }
        for (int i = 0; i < 10; i++) if (g_ptr[i].id == id && g_ptr[i].target == C_THROW) {
            if (now_s() - g_ptr[i].t0 < QUICK_S) { g_qt0 = now_s(); fprintf(stderr, "[touch] quick throw\n"); }   // a tap: thrown at once (recompute_locked)
            else { g_lock_until = now_s() + 0.25; fprintf(stderr, "[touch] aimed throw\n"); } }   // held: ZR let go now is the throw; the lock stays a moment
        if (0) {
            g_aim = !g_aim; if (!g_aim) g_lock_until = now_s() + 0.25; fprintf(stderr, "[touch] %s\n", g_aim ? "aiming: right stick or a drag on the right aims, lifting it throws" : "throw"); }
        // gestures outside the controls (stick or camera area): a quick tap (under 0.25 s, barely moved) is a tap on a menu item while a menu shows (touch_menu.c),
        // else, on the camera side, A (talk, pick up, investigate); two fingers tapping together are B (back)
        for (int i = 0; i < 10; i++) if (g_ptr[i].id == id && !g_ptr[i].pm && (g_ptr[i].target == C_CAM || (g_ptr[i].target == C_STICK && !touch_menu_active())) && !g_ptr[i].thr && now_s() - g_ptr[i].t0 < 0.3 &&
                                         fabsf(g_ptr[i].x - g_ptr[i].x0) < g_h * 0.02f && fabsf(g_ptr[i].y - g_ptr[i].y0) < g_h * 0.02f) {
            double t = now_s();
            if (t - g_two_t < 0.4 && (field_gest() || touch_menu_active()) && !touch_menu_blocked()) { g_two_t = 0; g_tap_mute = t + 0.3; if (g_aim) { g_aim = 0; for (int j = 0; j < 10; j++) g_ptr[j].aim = 0; fprintf(stderr, "[touch] aim cancelled\n"); }   // two fingers: B, and no throw
                dm_input_press(DM_BTN_B, 80000000ull); click_locked(); }
            else if (t >= g_tap_mute && !g_ptr[i].lp) { static int dg = -1; if (dg < 0) dg = getenv("DM_TOUCH_DIAG") != NULL; if (dg && !touch_menu_active()) touch_menu_tap(g_ptr[i].x0, g_ptr[i].y0, g_w, g_h);   // (diagnosis: what is under the tap)
                uint64_t hb = GESTURES && field_gest() && !touch_menu_active() && !touch_menu_cutscene() && !touch_menu_blocked() ? hud_hint(g_ptr[i].x0, g_ptr[i].y0) : 0;
                if (hb) { dm_input_press_frames(hb, 150000000ull, 4); click_locked(); static int nh; if (nh++ < 20) fprintf(stderr, "[touch] HUD hint %s\n", hb == DM_BTN_UP ? "up" : hb == DM_BTN_DOWN ? "down" : "minus"); }
                else if (touch_menu_active() && menu_back(g_ptr[i].x0, g_ptr[i].y0)) { touch_menu_back(); click_locked(); }
                else if (touch_menu_active()) touch_menu_tap(g_ptr[i].x0, g_ptr[i].y0, g_w, g_h);
                else if (touch_menu_blocked()) { static int nb; if (nb++ < 10) fprintf(stderr, "[touch] tap on a menu that takes no taps (Menu taps: moves only): nothing\n"); }
                else if (GESTURES && field_gest() && g_ptr[i].target == C_CAM) { dm_input_press(DM_BTN_A, 80000000ull); click_locked(); } }
        }
        // swipes on an open menu (outside the controls): left / right move across its list, one item per 0.08 of the screen height travelled (finger left =
        // the next one to the right); up / down scroll it with the right stick while the finger is down (recompute_locked)
        for (int i = 0; i < 10; i++) if (GESTURES && g_ptr[i].id == id && !g_ptr[i].pm && g_ptr[i].target == C_CAM && touch_menu_active() && !touch_menu_map()) {
            float sx = g_ptr[i].x - g_ptr[i].x0, sy = g_ptr[i].y - g_ptr[i].y0, d = fmaxf(fabsf(sx), fabsf(sy));
            if (d < g_h * 0.05f) continue;
            int n = (int)(d / (g_h * 0.08f) + 0.5f); if (n < 1) n = 1; if (n > 5) n = 5;
            if (fabsf(sy) >= fabsf(sx)) continue; touch_menu_scroll(sx < 0 ? n : -n, 0);
            click_locked();
        }
        // the selector: a sideways swipe moves through the items (swipe left = the next one, R; right = the previous one, L), as a carousel; a tap on a side bubble
        // selects it (L / R), on the middle bubble throws it (ZR), on the swap icon switches items / Pokémon (X)
        for (int i = 0; i < 10; i++) if (g_ptr[i].id == id && g_ptr[i].target == C_SEL) {
            float sx = g_ptr[i].x - g_ptr[i].x0, sy = g_ptr[i].y - g_ptr[i].y0; uint64_t sb = 0;
            if (fabsf(sx) > g_h * 0.035f && fabsf(sx) > fabsf(sy)) sb = sx < 0 ? DM_BTN_R : DM_BTN_L;
            else if (sy < -g_h * 0.06f && fabsf(sy) > fabsf(sx)) sb = DM_BTN_ZR;   // flicked up: throw
            else if (fabsf(sx) < g_h * 0.02f && fabsf(sy) < g_h * 0.02f && now_s() - g_ptr[i].t0 < 0.4) {
                int part = sel_part(g_ptr[i].x0, g_ptr[i].y0);
                sb = part == SEL_LEFT ? DM_BTN_L : part == SEL_RIGHT ? DM_BTN_R : part == SEL_SWAP ? DM_BTN_X : DM_BTN_ZR; }
            if (sb) { dm_input_press_frames(sb, 150000000ull, 4); click_locked(); static int nl; if (nl++ < 20) fprintf(stderr, "[touch] selector %s\n", sb == DM_BTN_L ? "L" : sb == DM_BTN_R ? "R" : sb == DM_BTN_X ? "X" : "ZR"); }
        }
        // quick swipes on the camera side (under 0.35 s, a tenth of the screen height or more): left / right = L / R (the item or Pokémon), down = X (items / Pokémon).
        //   Off unless DM_TOUCH_CAM_SWIPES=1: a quick turn of the camera is the same swipe, and it switched the Pokémon as the camera turned (Galaxy S25+, 2026-11-20).
        //   The selector's own swipes and taps (above) and the L / R buttons switch them
        static int cam_sw = -1; if (cam_sw < 0) { const char *e = getenv("DM_TOUCH_CAM_SWIPES"); cam_sw = e && !strcmp(e, "1"); }
        for (int i = 0; i < 10; i++) if (cam_sw && GESTURES && field_gest() && g_ptr[i].id == id && g_ptr[i].target == C_CAM && !g_ptr[i].thr && !g_ptr[i].lp && now_s() - g_ptr[i].t0 < 0.35 && !touch_menu_active() && !touch_menu_blocked()) {
            float sx = g_ptr[i].x - g_ptr[i].x0, sy = g_ptr[i].y - g_ptr[i].y0; uint64_t sb = 0;
            if (fabsf(sx) > g_h * 0.10f && fabsf(sy) < fabsf(sx) * 0.6f) sb = sx > 0 ? DM_BTN_R : DM_BTN_L;
            else if (sy > g_h * 0.10f && fabsf(sx) < sy * 0.6f) sb = DM_BTN_X;
            if (sb) { dm_input_press(sb, 80000000ull); click_locked(); g_cam_vx = g_cam_vy = 0; }
        }
        for (int i = 0; i < 10; i++) if (g_ptr[i].id == id && g_ptr[i].target == C_MENU && hit(C_MENU, g_ptr[i].x, g_ptr[i].y, 1.5f)) { click_locked(); front_open_menu(0); }
        for (int i = 0; i < 10; i++) if (g_ptr[i].id == id) { if (g_ptr[i].target == C_CAM) g_cam_vx = g_cam_vy = 0; g_ptr[i].id = -1; }
    }
    // A finger the system never lifted: every move (and every new finger) lists all fingers down, so one held here that the event does not list has gone without
    //   its UP (a system gesture or panel took it). It let go of its button or stick then; before, it stayed pressed until the next first finger (ghost presses)
    if (act == AMOTION_EVENT_ACTION_MOVE || act == AMOTION_EVENT_ACTION_POINTER_DOWN)
        for (int i = 0; i < 10; i++) if (g_ptr[i].id >= 0) { int seen = 0;
            for (size_t k = 0; k < AMotionEvent_getPointerCount(e) && !seen; k++) seen = AMotionEvent_getPointerId(e, k) == g_ptr[i].id;
            if (!seen) { static int nl; if (nl++ < 20) fprintf(stderr, "[touch] a finger on control %d was never lifted by the system: let go\n", g_ptr[i].target);
                if (g_ptr[i].target == C_CAM) g_cam_vx = g_cam_vy = 0; g_ptr[i].id = -1; } }
    if (act == AMOTION_EVENT_ACTION_MOVE || act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN)
        for (size_t k = 0; k < AMotionEvent_getPointerCount(e); k++) {
            int32_t id = AMotionEvent_getPointerId(e, k);
            for (int i = 0; i < 10; i++) if (g_ptr[i].id == id) {
                g_ptr[i].x = EV_X(e, k); g_ptr[i].y = EV_Y(e, k);
                if (g_ptr[i].target == C_CAM && !g_ptr[i].thr && act == AMOTION_EVENT_ACTION_MOVE && GESTURES && field_gest() && !look_on() && now_s() - g_ptr[i].t0 < 0.3 && !touch_menu_active() && !touch_menu_blocked()) {   // a quick swipe up: a throw
                    float up = g_ptr[i].y0 - g_ptr[i].y; if (up > g_h * 0.10f && fabsf(g_ptr[i].x - g_ptr[i].x0) < up * 0.5f) { g_ptr[i].thr = 1; g_cam_vx = g_cam_vy = 0; click_locked(); }
                }
                if ((g_ptr[i].target == C_CAM || g_ptr[i].target == C_THROW) && !g_ptr[i].thr && act == AMOTION_EVENT_ACTION_MOVE) {   // the finger's speed, smoothed (the throw button's finger aims)
                    double t = now_s(), dt = t - g_ptr[i].lt;
                    if (g_ptr[i].lk < 2 && look_on()) { float far = hypotf(g_ptr[i].x - g_ptr[i].x0, g_ptr[i].y - g_ptr[i].y0);   // (a tap's tremble turns nothing; the turn starts from here, without a jump)
                        if (far > g_h * 0.02f) { if (!g_ptr[i].lk) { g_ptr[i].qx = g_ptr[i].x; g_ptr[i].qy = g_ptr[i].y; } g_ptr[i].lk = 2; }
                        else if (far > g_h * 0.008f && !g_ptr[i].lk) { g_ptr[i].lk = 1; g_ptr[i].qx = g_ptr[i].x; g_ptr[i].qy = g_ptr[i].y; } }
                    if (g_ptr[i].lk) { if (!g_edit && !touch_menu_active() && !touch_menu_map() && look_on()) {
                        int fine = g_aim || g_ptr[i].lp || g_ptr[i].target == C_THROW; for (int j = 0; j < 10; j++) if (g_ptr[j].id >= 0 && (g_ptr[j].lp || g_ptr[j].target == C_THROW)) fine = 1;
                        float k = (float)cam_pct() / 100.0f * (fine ? AIM_FINE_PCT / 100.0f : 1.0f) / g_h;
                        if (fine && dm_cam_aim_pct) k *= (float)dm_cam_aim_pct() / 100.0f;
                        int iv = dm_cam_invert ? dm_cam_invert() : 0;
                        dm_look_add((g_ptr[i].x - g_ptr[i].qx) * (iv & 1 ? -k : k), (g_ptr[i].y - g_ptr[i].qy) * (iv & 2 ? k : -k)); }
                        g_ptr[i].qx = g_ptr[i].x; g_ptr[i].qy = g_ptr[i].y; }
                    if (dt > 0.001) { float vx = (g_ptr[i].x - g_ptr[i].lx) / (float)dt, vy = (g_ptr[i].y - g_ptr[i].ly) / (float)dt;
                        g_cam_vx = g_cam_vx * 0.5f + vx * 0.5f; g_cam_vy = g_cam_vy * 0.5f + vy * 0.5f; g_cam_t = t;
                        g_ptr[i].lx = g_ptr[i].x; g_ptr[i].ly = g_ptr[i].y; g_ptr[i].lt = t; }
                }
                if (g_ptr[i].target >= C_A && g_ptr[i].target <= C_Y)   // sliding across the face buttons
                    for (int c = C_A; c <= C_Y; c++) if (c != g_ptr[i].target && hit(c, g_ptr[i].x, g_ptr[i].y, 1.0f)) { g_ptr[i].target = c; g_held_until[c] = now_s() + 0.08; break; }
            }
        }
    recompute_locked();
    if (g_btn & ~before) click_locked();   // a new press: one click
    *btn = g_btn; s[0] = g_lx; s[1] = g_ly; s[2] = g_rx; s[3] = g_ry;
    pthread_mutex_unlock(&g_mu);
}
void touch_ui_hide(void) { pthread_mutex_lock(&g_mu); g_visible = 0; pthread_mutex_unlock(&g_mu); }
// The menu's Touch test (GameMenu.java touchTest, android_main.c): the controls as laid out now ("name x y radius shown" a line, window pixels) and what a finger
//   landing at (x, y) would hold. Read only: no finger, button or stick of the game changes
int touch_ui_probe(char *out, int n) {
    pthread_mutex_lock(&g_mu); int k = 0; out[0] = 0;
    if (g_w > 0) for (int c = 0; c < NCTL && k < n; c++) { if (c == C_CAM || c == C_SEL || (c == C_BACK && !g_c[c].shown)) continue;
        k += snprintf(out + k, (size_t)(n - k), "%s %.0f %.0f %.0f %d\n", CTL_NAME[c], g_c[c].cx / g_isx, g_c[c].cy / g_isy, g_c[c].r / g_isy, g_c[c].shown && !ctl_off(c)); }   // (window pixels)
    pthread_mutex_unlock(&g_mu); return k < n ? k : n - 1;
}
const char *touch_ui_target_name(float x, float y) {
    pthread_mutex_lock(&g_mu); int t = g_w > 0 ? target_at(x * g_isx, y * g_isy) : -2; pthread_mutex_unlock(&g_mu);
    return t == -2 ? "" : t < 0 ? "none" : CTL_NAME[t];
}
// The app lost focus or went to the background (android_main.c): every finger let go. Android does not always send the lift or a cancel for fingers down when a
//   panel opens over the game (the notification shade, Game Booster, the ☰ menu), and the buttons they held stayed pressed
void touch_ui_release(void) {
    pthread_mutex_lock(&g_mu); int n = 0, seen = g_w > 0;   // (before the first touch the table is not set up yet: its zeros are no fingers)
    for (int i = 0; i < 10; i++) { if (seen && g_ptr[i].id >= 0) n++; g_ptr[i].id = -1; g_ep[i].id = -1; }
    g_pinch.active = 0; g_aim = 0; g_cam_vx = g_cam_vy = 0; for (int c = 0; c < NCTL; c++) g_held_until[c] = 0;
    recompute_locked(); dm_input_set(g_btn, g_lx, g_ly, g_rx, g_ry);
    pthread_mutex_unlock(&g_mu);
    if (n) fprintf(stderr, "[touch] focus lost with %d finger%s down: let go\n", n, n == 1 ? "" : "s");
}
// GameActivity.java: a controller connected hides the controls at once (no input needed first); the last one disconnected shows them again
void touch_ui_pad(int connected) { pthread_mutex_lock(&g_mu); g_visible = !connected; if (!connected) g_touch_t = now_s(); pthread_mutex_unlock(&g_mu); }
#else
// Mac test hook (DM_OVL_SHOT): show control c as held, the stick pushed by (dx, dy) in units of its radius
void touch_ui_demo(int c, float dx, float dy) {
    pthread_mutex_lock(&g_mu); layout(1, 1); g_ptr[0].id = 1; g_ptr[0].target = c; g_btn = c >= C_A && c < NCTL ? g_c[c].btn : 0; g_w = g_h = 0; pthread_mutex_unlock(&g_mu);
    (void)dx; (void)dy;
}
#endif

// ---------- drawing ----------
// The front end's input push for what changes with time alone (a tap's hold running out, the camera coming to rest): called once a frame by the drawing
#ifdef __ANDROID__
static void frame_input_locked(void) {
    edit_holds_locked(); if (g_edit) return;   // (the editor: the game gets nothing)
    uint64_t b0 = g_btn; int32_t l0 = g_lx, l1 = g_ly, r0 = g_rx, r1 = g_ry;
    { double t = now_s();   // a button held by a finger for 5 s, once a finger (a palm or a resting thumb on Down / Up: the ghost presses of #7)
      for (int i = 0; i < 10; i++) if (g_ptr[i].id >= 0 && !g_ptr[i].held_log && g_ptr[i].target >= C_A && g_ptr[i].target != C_THROW && t - g_ptr[i].t0 > 5.0) { g_ptr[i].held_log = 1;
          static int nl; if (nl++ < 30) fprintf(stderr, "[touch] control %d held 5 s by a finger at (%.0f, %.0f) of %.0fx%.0f\n", g_ptr[i].target, g_ptr[i].x, g_ptr[i].y, g_w, g_h); }
      // a button held 30 s with no touch event at all (no finger moved, none landed or lifted): a finger Android lost track of without telling us (Arceus #49
      //   #62 #82, touch dead after a save until a restart; #7 ghost presses). A real one that rests 30 s on a button alone is let go too: lift and touch again.
      //   Fingers on the sticks and the camera are left alone (a thumb can rest on a stick)
      if (t - g_touch_t > 30.0) for (int i = 0; i < 10; i++) if (g_ptr[i].id >= 0 && g_ptr[i].target >= C_A && g_ptr[i].target != C_THROW && g_ptr[i].target != C_SEL) {
          int only = 1; for (int j = 0; j < 10; j++) if (j != i && g_ptr[j].id >= 0 && g_ptr[j].target < C_A) only = 0;
          if (!only) continue;
          static int nr; if (nr++ < 20) fprintf(stderr, "[touch] control %d held 30 s with no touch event: let go (a finger the system lost)\n", g_ptr[i].target);
          g_ptr[i].id = -1; g_held_until[g_ptr[i].target] = 0; } }
    recompute_locked();
    if (g_btn != b0 || g_lx != l0 || g_ly != l1 || g_rx != r0 || g_ry != r1) dm_input_set(g_btn, g_lx, g_ly, g_rx, g_ry);   // (the left stick too: a menu drag lets go of it at a list's edge)
}
#else
static void frame_input_locked(void) {}
#endif
static dm_ovl_item *add(dm_ovl_item *it, int *n, int max, float cx, float cy, float r, int shape, int R, int G, int B, float a) {
    if (*n >= max) return NULL;
    dm_ovl_item *o = &it[(*n)++];
    *o = (dm_ovl_item){ cx - r, cy - r, 2 * r, 2 * r, clampf(R, 0, 255) / 255.0f, clampf(G, 0, 255) / 255.0f, clampf(B, 0, 255) / 255.0f, clampf(a, 0, 1), shape, 0.1f, 0.4f, OVL_G_NONE, 0.5f, 0 };
    return o;
}
// a frosted-glass bubble (grey and see-through, so it sits on the game's picture instead of standing out from it): a soft shadow, a darker rim, the body,
//   a faint shine, a thin light rim; the label on top. Pressed: lighter. lit: a control that is on (lock-on), a brighter frost
// The game's own HUD block in the bottom right (the party Pokemon / items selector, its count and name; game picture coordinates 1460-1920 x 800-1080):
//   a button over it keeps only its light rim and label, so the icons there are never dulled by the grey glass. The top is 800, where the item / party circles
//   start: B's default place ends at 760, and a top there made B flip between the two looks as it shrank and grew when pressed
// Legends: Arceus's block only (the touch-menu game, GESTURES_ON): Sword / Shield and Scarlet / Violet have no such block there, and with it their A, B and Y
//   (inside those coordinates) lost the grey body while X (above them) kept it; every button of theirs now has the frosted body (the shared tree's look: before
//   it, Galar's and Paldea's buttons were blue)
static int over_hud(float x, float y, float r) {
    if (!GESTURES_ON) return 0;
    float x0, y0, x1, y1; sel_to_win(1460, 800, &x0, &y0); sel_to_win(1920, 1080, &x1, &y1);
    float nx = x < x0 ? x0 : x > x1 ? x1 : x, ny = y < y0 ? y0 : y > y1 ? y1 : y;
    return (nx - x) * (nx - x) + (ny - y) * (ny - y) < r * r;
}
static void bubble(dm_ovl_item *it, int *n, int max, const ctl *c, int on, int lit, float a) {
    float r = on ? c->r * 0.95f : c->r, x = c->cx, y = c->cy, th = g_h / 1080.0f;
    int g = lit ? 150 : 52; if (on) g += 60;
    float fill = over_hud(x, y, c->r) ? 0.0f : 1.0f;   // (over the game's HUD: rim and label only; judged at the button's own size, so pressing it never changes its look)
    add(it, n, max, x, y + r * 0.05f, r * 1.02f, OVL_DISC, 0, 0, 0, 0.18f * a * fill);
    add(it, n, max, x, y, r, OVL_DISC, g / 2, g / 2, g / 2 + 2, 0.40f * a * fill);
    add(it, n, max, x, y, r * 0.90f, OVL_DISC, g, g + 2, g + 6, (on || lit ? 0.70f : 0.45f) * a * fill);
    add(it, n, max, x - r * 0.28f, y - r * 0.38f, r * 0.22f, OVL_DISC, 255, 255, 255, 0.10f * a * fill);
    dm_ovl_item *o = add(it, n, max, x, y, r * 0.90f, OVL_RING, 235, 236, 240, (on || lit ? 0.80f : 0.50f) * a); if (o) o->ring = clampf(2.4f * th / (r * 0.9f), 0.02f, 0.2f);
    o = add(it, n, max, x, y, r, OVL_DISC, 0, 0, 0, 0); if (o) { o->glyph = c->glyph; o->gscale = c->glyph == OVL_G_ZL || c->glyph == OVL_G_ZR ? 0.62f : 0.55f; o->galpha = a; }
}
// the throw button: a Poké Ball as the game's HUD shows it (shadow, dark rim, red top half, white bottom half, a dark band, the white centre button), pressed = slightly smaller and brighter
static void pokeball(dm_ovl_item *it, int *n, int max, const ctl *c, int on, float a) {
    float r = on ? c->r * 0.93f : c->r, x = c->cx, y = c->cy, th = g_h / 1080.0f; int lift = on ? 40 : 0;
    add(it, n, max, x, y + r * 0.07f, r * 1.03f, OVL_DISC, 5, 20, 40, 0.35f * a);
    add(it, n, max, x, y, r, OVL_DISC, 30, 30, 36, 0.92f * a);
    add(it, n, max, x, y, r * 0.90f, OVL_DISC, 238, 238, 242, 0.95f * a);
    add(it, n, max, x, y, r * 0.90f, OVL_HALF, 215 + lift / 3, 35 + lift, 40 + lift, 0.97f * a);
    dm_ovl_item *o = add(it, n, max, x, y, r * 0.90f, OVL_RRECT, 30, 30, 36, 0.95f * a); if (o) { o->y = y - r * 0.08f; o->h = r * 0.16f; o->radius = 0.5f; }
    add(it, n, max, x, y, r * 0.30f, OVL_DISC, 30, 30, 36, 0.95f * a);
    add(it, n, max, x, y, r * 0.21f, OVL_DISC, 250, 250, 250, 0.98f * a);
    add(it, n, max, x - r * 0.32f, y - r * 0.45f, r * 0.18f, OVL_DISC, 255, 255, 255, 0.35f * a);
    o = add(it, n, max, x, y, r, OVL_RING, 210, 225, 240, 0.9f * a); if (o) o->ring = clampf(2.6f * th / r, 0.01f, 0.2f);
}
// the settings button: a bubble with three white bars (☰)
static void menu_icon(dm_ovl_item *it, int *n, int max, const ctl *c, float a) {
    bubble(it, n, max, c, 0, 0, a);
    float bw = c->r * 0.95f, bh = c->r * 0.13f;
    for (int k = -1; k <= 1; k++) { dm_ovl_item *o = add(it, n, max, c->cx, c->cy, c->r, OVL_RRECT, 255, 255, 255, 0.95f * a);
        if (o) { o->x = c->cx - bw / 2; o->y = c->cy + k * c->r * 0.30f - bh / 2; o->w = bw; o->h = bh; o->radius = 0.5f; } }
}
// the back button, as the game draws its button prompts (the Satchel's "B Back"): a near-white disc with a dark B, a faint shadow; pressed = greyer
static void back_button(dm_ovl_item *it, int *n, int max, const ctl *c, int on, float a) {
    float r = c->r, x = c->cx, y = c->cy; int v = on ? 190 : 238;
    add(it, n, max, x, y + r * 0.10f, r * 1.04f, OVL_DISC, 0, 0, 0, 0.30f * a);
    dm_ovl_item *o = add(it, n, max, x, y, r, OVL_DISC, v, v, v, 0.97f * a);
    if (o) { o->glyph = c->glyph; o->gscale = 0.62f; o->galpha = a; o->gdark = 0.85f; }
}
// the stick, in the same frosted grey: a faint base with a light ring and an inner ring, and a grey knob
static void compass(dm_ovl_item *it, int *n, int max, float a, float g_stick_x, float g_stick_y, float g_knob_x, float g_knob_y, float r) {   // (base, knob, radius)
    float th = g_h / 1080.0f, kr = r * 0.42f, fill = over_hud(g_stick_x, g_stick_y, r) ? 0.0f : 1.0f;   // (over the game's HUD: rings only)
    add(it, n, max, g_stick_x, g_stick_y, r, OVL_DISC, 40, 42, 46, 0.28f * a * fill);
    dm_ovl_item *o = add(it, n, max, g_stick_x, g_stick_y, r, OVL_RING, 235, 236, 240, 0.50f * a); if (o) o->ring = clampf(2.4f * th / r, 0.01f, 0.2f);
    o = add(it, n, max, g_stick_x, g_stick_y, r * 0.80f, OVL_RING, 235, 236, 240, 0.18f * a); if (o) o->ring = clampf(1.6f * th / (r * 0.8f), 0.01f, 0.2f);
    add(it, n, max, g_knob_x, g_knob_y + kr * 0.10f, kr, OVL_DISC, 0, 0, 0, 0.18f * a);
    add(it, n, max, g_knob_x, g_knob_y, kr, OVL_DISC, 120, 122, 128, 0.62f * a);
    add(it, n, max, g_knob_x, g_knob_y - kr * 0.30f, kr * 0.6f, OVL_DISC, 255, 255, 255, 0.10f * a);
    o = add(it, n, max, g_knob_x, g_knob_y, kr, OVL_RING, 240, 240, 245, 0.75f * a); if (o) o->ring = clampf(2.2f * th / kr, 0.02f, 0.3f);
}
// the player's settings (env.txt, set on the app's settings screen): DM_TOUCH_OPACITY 20-100 (%), DM_TOUCH_FADE seconds untouched before the controls go faint (0 = never)
static float g_opacity = -1, g_fade = 3.0f;
// the in-game menu changed one (android_main.c nativeSetting): value NULL = back to the default
void touch_ui_setting(const char *key, const char *value) {
    pthread_mutex_lock(&g_mu);
    if (!strcmp(key, "DM_TOUCH_OPACITY")) g_opacity = value ? clampf((float)atof(value) / 100.0f, 0.2f, 1.0f) : 1.0f;
    else if (!strcmp(key, "DM_TOUCH_FADE")) g_fade = value ? fmaxf(0.0f, (float)atof(value)) : 3.0f;
    else if (!strcmp(key, "DM_TOUCH_GESTURES")) g_field_gest = !(value && !strcmp(value, "off"));
    else if (!strcmp(key, "DM_TOUCH_EDGE_RUN")) g_edge_run = ARC_MOVES && GESTURES_ON && !(value && !strcmp(value, "off"));
    else if (!strcmp(key, "DM_TOUCH_RIDE_SWIPE")) g_ride_swipe = ARC_MOVES && GESTURES_ON && !(value && !strcmp(value, "off"));
    else if (!strcmp(key, "DM_TOUCH_SIZE")) { float v = value ? (float)atof(value) : 100.0f; g_size = (v < 80 || v > 130 ? 100.0f : v) / 100.0f; g_w = g_h = 0; }   // (laid out again at the next frame)
    else if (!strcmp(key, "DM_TOUCH_L3R3")) { g_l3r3 = value && !strcmp(value, "on"); g_w = g_h = 0; }   // (laid out again on the next frame)
    else if (!strcmp(key, "DM_TOUCH_ZLZR")) { g_zlzr = value && !strcmp(value, "on") ? 1 : value && !strcmp(value, "off") ? 0 : -1; g_w = g_h = 0; }
    else if (!strcmp(key, "DM_TOUCH_STICKS")) { g_float = value && !strcmp(value, "floating"); g_w = g_h = 0; }
    else if (!strcmp(key, "DM_TOUCH_CAM_SENS")) { int v = value ? atoi(value) : 100; g_cam_pct = v < 25 || v > 300 ? 100 : v; }
    else if (!strcmp(key, "DM_TOUCH_CAMERA")) { g_cam_stick = value && !strcmp(value, "stick"); g_cam_drag = value && *value; }
    else if (!strcmp(key, "DM_TOUCH_RSTICK")) { g_rs_off = value && !strcmp(value, "off"); g_w = g_h = 0; }
    else if (!strcmp(key, "DM_TOUCH_MENU")) touch_menu_mode(value);
#ifdef __ANDROID__
    else { void touch_ui_haptic_setting(const char *, const char *); touch_ui_haptic_setting(key, value); }   // DM_TOUCH_HAPTIC, DM_RUMBLE
#endif
    g_touch_t = now_s();
    pthread_mutex_unlock(&g_mu);
}
#ifdef __ANDROID__
// the in-game menu's "Move the touch controls": the layout editor (as holding − for 2 s)
void touch_ui_edit(void) {
    pthread_mutex_lock(&g_mu);
    if (!g_edit) { g_edit = 1; for (int i = 0; i < 10; i++) { g_ptr[i].id = -1; g_ep[i].id = -1; } g_btn = 0; g_lx = g_ly = g_rx = g_ry = 0; dm_input_set(0, 0, 0, 0, 0); g_visible = 1; g_touch_t = now_s(); }
    pthread_mutex_unlock(&g_mu);
}
#endif
static void prefs(void) {
    if (g_opacity >= 0) return;
    const char *o = getenv("DM_TOUCH_OPACITY"), *f = getenv("DM_TOUCH_FADE");
    g_opacity = o ? clampf((float)atof(o) / 100.0f, 0.2f, 1.0f) : 1.0f; if (f) g_fade = fmaxf(0.0f, (float)atof(f));
}
int front_overlay(dm_ovl_item *it, int max, int width, int height) {
    pthread_mutex_lock(&g_mu); prefs();
    g_dw = (float)width; g_dh = (float)height;   // (touch_ui_event lays out in this size too)
    layout((float)width, (float)height); back_place_locked();
    frame_input_locked();
    int n = 0;
    if (g_visible && g_edit) {   // the editor: every control at full strength with a yellow ring, the hidden ones as ghosts
        for (int c = 0; c < NCTL; c++) { if (c == C_CAM || ctl_off(c)) continue; const ctl *k = &g_c[c];
            if (c == C_BACK || c == C_SEL) continue;   // (placed by the game's own list / HUD: not the player's to move)
            if (!GESTURES_ON && (c == C_THROW || c == C_LOCK)) continue;   // (the Poké Ball and lock-on are Legends: Arceus's: no ghosts of them in the other games' editor)
            if (GESTURES_ON && !k->shown && !g_ov[c].set && c != C_PLUS && c != C_MINUS && c != C_STICK && c != C_MENU) continue;
            float a = k->shown ? 1.0f : 0.3f;
            if (c == C_STICK || c == C_RSTICK) compass(it, &n, max, a, k->cx, k->cy, k->cx, k->cy, k->r);
            else if (c == C_THROW) pokeball(it, &n, max, k, 0, a); else if (c == C_MENU) menu_icon(it, &n, max, k, a); else bubble(it, &n, max, k, 0, 0, a);
            int sel = c == g_sel; float rr = k->r * (sel ? 1.22f : 1.12f);   // (the one a pinch sizes: a thicker, paler ring)
            dm_ovl_item *o = add(it, &n, max, k->cx, k->cy, rr, OVL_RING, 255, sel ? 245 : 210, sel ? 190 : 60, 0.95f * a); if (o) o->ring = clampf((sel ? 7.0f : 4.0f) * (g_h / 1080.0f) / rr, 0.02f, 0.3f); }
    } else if (g_visible) {
        double t = now_s(); int idle = (g_fade > 0 && t - g_touch_t > g_fade) && !g_btn && !g_stick_on && !g_rstick_on;   // nothing touched for the fade time: everything faint (in menus and cutscenes too: hiding them there broke the flow of play)
        float ia = idle ? 0.22f : 1.0f;
        // Legends: Arceus: every control at the same strength (the lower ones had faded on their own, 2 s after their last touch, and the sticks were drawn at 75 %: the
        //   bottom of the screen looked more see-through than the top). Sword / Shield and Scarlet / Violet as released: the D-pad and the right stick fade 2 s
        //   after their last touch (they sit over the dialogue box) and the sticks are drawn at 75 %. Opacity and the idle fade still apply to all
        int faint = !GESTURES_ON && t - g_inner_t > 2.0;
        int menu = GESTURES_ON && touch_menu_active();   // its items are tapped: the buttons go (target_at)
        for (int c = C_A; c < NCTL; c++) { if (!g_c[c].shown || (menu && (c == C_THROW || c == C_LOCK))) continue;
            int on = (g_btn & g_c[c].btn) != 0; float al = c >= C_UP && c <= C_RIGHT && faint && !on ? 0.25f : 1.0f; if (idle) al = fminf(al, ia);
            if (c == C_THROW) { pokeball(it, &n, max, &g_c[c], on, al);
                int aiming = 0; for (int i = 0; i < 10; i++) if (g_ptr[i].id >= 0 && g_ptr[i].target == C_THROW && t - g_ptr[i].t0 >= QUICK_S) aiming = 1;
                if (aiming || g_qt0 >= 0) { dm_ovl_item *o = add(it, &n, max, g_c[c].cx, g_c[c].cy, g_c[c].r * 1.22f, OVL_RING, 255, 214, 80, 0.95f); if (o) o->ring = 0.14f; }   // aiming / thrown: a gold ring
                continue; }
            if (c == C_BACK) { back_button(it, &n, max, &g_c[c], on, 1.0f); continue; }   // never faint: it is the menu's own control
            if (c == C_LOCK) {   // lock-on: a reticle, a brighter frost while on
                bubble(it, &n, max, &g_c[c], g_lockon, g_lockon, g_lockon ? 1.0f : al); float r = g_c[c].r;
                dm_ovl_item *o = add(it, &n, max, g_c[c].cx, g_c[c].cy, r * 0.55f, OVL_RING, 255, 255, 255, 0.95f * (g_lockon ? 1.0f : al)); if (o) o->ring = 0.28f;
                add(it, &n, max, g_c[c].cx, g_c[c].cy, r * 0.14f, OVL_DISC, 255, 255, 255, 0.95f * (g_lockon ? 1.0f : al));
                continue; }
            if (c == C_MENU) { menu_icon(it, &n, max, &g_c[c], idle ? fmaxf(al, 0.45f) : al); continue; }   // (never quite gone: it is how the settings are found)
            bubble(it, &n, max, &g_c[c], on, 0, al);
            if (c >= C_UP && c <= C_RIGHT && al == 1.0f) { float r = g_c[c].r, ox = c == C_LEFT ? -0.42f : c == C_RIGHT ? 0.42f : 0, oy = c == C_UP ? -0.42f : c == C_DOWN ? 0.42f : 0;
                add(it, &n, max, g_c[c].cx + ox * r, g_c[c].cy + oy * r, r * 0.22f, OVL_DISC, 255, 255, 255, 0.9f); } }
        compass(it, &n, max, g_stick_on ? 1.0f : idle ? ia : GESTURES_ON ? 1.0f : 0.75f, g_stick_x, g_stick_y, g_knob_x, g_knob_y, g_c[C_STICK].r);
        if (g_c[C_RSTICK].shown) compass(it, &n, max, g_rstick_on ? 1.0f : idle ? ia : GESTURES_ON ? 1.0f : faint ? 0.25f : 0.75f, g_c[C_RSTICK].cx,
             g_c[C_RSTICK].cy, g_rknob_x, g_rknob_y, g_c[C_RSTICK].r);
        for (int i = 0; i < n; i++) { it[i].a *= g_opacity; it[i].galpha *= g_opacity; }
    }
    pthread_mutex_unlock(&g_mu);
    return n;
}
