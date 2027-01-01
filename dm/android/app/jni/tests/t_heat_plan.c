// The phone's own heat limits (heat_plan.h): the table, Android's list, readings while playing, the GPU budget against the one curve before, on readings from real logs.
// Linux / WSL: cc -Wall -o /tmp/t_heat_plan t_heat_plan.c && /tmp/t_heat_plan
#include "../heat_plan.h"
#include "../../../../gfx/native/nr_res_judge.h"   // (rj_hot: what the budget does to the scale)
#include <math.h>
#include <stdio.h>
static int fails, checks;
#define CHECK(c, m) do { checks++; if (!(c)) { printf("FAIL %s\n", m); fails++; } } while (0)
#define NEAR(a, b) (fabsf((a) - (b)) < 0.006f)
static float old(float hr) { return hr <= 0.7f ? 1.0f : hr >= 0.95f ? 0.7f : 1.0f - (hr - 0.7f) * 1.2f; }
int main(void) {
    heat_plan e5 = heat_plan_for("SM8850"), sd865 = heat_plan_for("SM8250"), none = heat_plan_for(NULL);
    CHECK(NEAR(e5.light, .82f) && NEAR(none.light, .83f) && NEAR(none.moderate, .88f), "the table, an unknown chip");
    // cool readings of the first (223 of them, 95 % at 0.81 or less, the middle 0.73): the whole budget at the middle; the old curve took some
    CHECK(heat_plan_budget(&e5, 0, .73f) == 1.0f && old(.73f) < 0.97f && heat_plan_budget(&e5, 0, .78f) == 1.0f, "cool: the whole budget");
    CHECK(NEAR(heat_plan_budget(&e5, 2, .88f), .7f) && old(.88f) > 0.78f, "moderate: the least, the old curve was still at 78 %");
    CHECK(heat_plan_budget(&sd865, 0, .87f) == 1.0f && NEAR(heat_plan_budget(&sd865, 2, .94f), .7f), "Snapdragon 865: its own range");
    for (float h = 0.5f, was = 1; h < 1.1f; h += 0.01f) { float b = heat_plan_budget(&e5, 1, h); if (b > was + 1e-6f || b < .7f - 1e-6f) { CHECK(0, "the budget only falls with heat"); break; } was = b; }
    CHECK(heat_plan_budget(&e5, 0, -1) == 1 && NEAR(heat_plan_budget(&e5, 1, -1), .85f) && NEAR(heat_plan_budget(&e5, 3, NAN), .7f), "no headroom: by the status");
    // a phone that was warm and rests again at 0.76 (status none): the full picture comes back; under the old curve it stayed at 90 % for ever
    CHECK(rj_hot(1, heat_plan_budget(&none, 0, .76f)) == 0 && rj_hot(1, old(.76f)) == 1, "back to the full picture at rest");
    CHECK(rj_hot(0, heat_plan_budget(&none, 1, .85f)) == 1 && rj_hot(0, heat_plan_budget(&none, 2, .88f)) == 2, "light: a step, moderate: two");
    heat_plan a = heat_plan_for("SM8850");
    CHECK(!heat_plan_android(&a, NAN, NAN) && !heat_plan_android(&a, 0, 0) && NEAR(a.light, .82f), "Android gives nothing: the table stays");
    CHECK(heat_plan_android(&a, .75f, .86f) && NEAR(a.light, .75f) && NEAR(a.moderate, .86f), "Android's own");
    heat_plan_see(&a, 0, .95f); CHECK(NEAR(a.light, .75f), "Android's own is not moved");
    CHECK(heat_plan_android(&a, NAN, .9f) && NEAR(a.light, .85f) && heat_plan_android(&a, .9f, .8f) && a.moderate > a.light, "half a list, a list in the wrong order");
    heat_plan u = heat_plan_for("other"); for (int i = 0; i < 20; i++) heat_plan_see(&u, 0, .91f);
    CHECK(NEAR(u.light, .91f) && u.moderate >= u.light + .019f, "a phone that is not light at 0.91: follows");
    for (int i = 0; i < 40; i++) heat_plan_see(&u, 1, .74f);
    CHECK(NEAR(u.light, .74f), "and back down");
    heat_plan_see(&u, 0, NAN); heat_plan_see(&u, -1, .5f); CHECK(NEAR(u.light, .74f), "no reading moves nothing");
    printf("%d checks, %d failed\n", checks, fails); return fails != 0;
}
