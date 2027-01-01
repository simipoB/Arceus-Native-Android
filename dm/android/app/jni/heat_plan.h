// This phone's own heat limits: the thermal headroom at which Android calls it light (1) and moderate (2); between them the automatic resolution gives way to the heat
//   (nr_tex.c nr_res_heat). Android's scale only fixes 1.0 = severe; where the others lie is the maker's choice: logs have light from 0.82 on one chip, whose cool,
//   playing readings are 0.66 to 0.81, and from 0.92 on another. One curve for every phone, 0.70 to 0.95, took picture from a cool phone of the first kind and was
//   still at 78 % of the budget at its moderate. From, in this order: Android's own list (AThermal_getThermalHeadroomThresholds, Android 15), the table below (logs,
//   12-25), the middle of those; the last two then follow what is read while playing. Pure: tests/t_heat_plan.c
#ifndef HEAT_PLAN_H
#define HEAT_PLAN_H
#include <ctype.h>
#include <string.h>

#define HEAT_LEAST 0.7f   // the smallest GPU budget
typedef struct { float light, moderate; const char *src; } heat_plan;
static heat_plan heat_plan_for(const char *model) {
    static const struct { const char *chip; float light, moderate; } T[] = { { "sm8850", 0.82f, 0.88f }, { "sm8250", 0.92f, 0.94f }, { "sm6475", 0.82f, 0.85f }, { "s5e8845", 0.83f, 0.90f }, { "s5e9945", 0.84f, 0.89f } };
    heat_plan p = { 0.83f, 0.88f, "the usual" }; char m[32]; size_t k = 0; for (; model && model[k] && k + 1 < sizeof m; k++) m[k] = (char)tolower((unsigned char)model[k]); m[k] = 0;
    for (unsigned i = 0; i < sizeof T / sizeof *T; i++) if (!strncmp(m, T[i].chip, strlen(T[i].chip))) { p.light = T[i].light; p.moderate = T[i].moderate; p.src = "this chip's"; }
    return p;
}
// Android's own numbers (NaN or 0: not given). 1: taken
static int heat_plan_android(heat_plan *p, float light, float moderate) {
    int l = light > 0.4f && light < 1.0f, m = moderate > 0.45f && moderate < 1.2f; if (!l && !m) return 0;
    if (!l) light = moderate - 0.05f;
    if (!m) moderate = light + 0.05f;
    if (moderate < light + 0.02f) moderate = light + 0.02f;
    p->light = light; p->moderate = moderate; p->src = "Android's"; return 1;
}
static float heat_plan_near(float v, float to) { float d = to - v; return d > 0.01f ? v + 0.01f : d < -0.01f ? v - 0.01f : to; }
// a reading while playing (status st, headroom hr) against a table's numbers: 0.01 a check towards it, so the status lagging behind the headroom moves little
static void heat_plan_see(heat_plan *p, int st, float hr) {
    if (!(hr > 0.3f && hr < 1.2f) || st < 0 || st > 2 || !strcmp(p->src, "Android's")) return;
    if ((st == 0 && hr > p->light) || (st >= 1 && hr < p->light)) p->light = heat_plan_near(p->light, hr);
    if ((st == 1 && hr > p->moderate) || (st == 2 && hr < p->moderate)) p->moderate = heat_plan_near(p->moderate, hr);
    if (p->light < 0.6f) p->light = 0.6f;
    if (p->light > 0.97f) p->light = 0.97f;
    if (p->moderate < p->light + 0.02f) p->moderate = p->light + 0.02f;
}
// the automatic resolution's GPU budget: whole until just under light, its least at moderate
static float heat_plan_budget(const heat_plan *p, int st, float hr) {
    if (!(hr >= 0)) return st >= 2 ? HEAT_LEAST : st == 1 ? 0.85f : 1.0f;
    float a = p->light - 0.04f, b = p->moderate - 0.01f; if (b < a + 0.04f) b = a + 0.04f;
    return hr <= a ? 1.0f : hr >= b ? HEAT_LEAST : 1.0f - (1.0f - HEAT_LEAST) * (hr - a) / (b - a);
}
#endif
