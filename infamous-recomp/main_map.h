/* Included by main_native.cpp only: the big map moves at the same speed at every frame rate.
 *
 * The map's script keeps a speed "per frame" (4 % of the visible width, 3 % when zoomed in). It lets that speed grow and fade with the
 * real frame time, but then adds it to the map's position once per frame: right at the game's 30 fps, twice as fast at 60, four times
 * at 120. Both places (stick, and the map gliding to a place by itself) get the speed from this function and use the result
 * as it is, so the frame time belongs in here: speed of a 30 fps frame * (frame time * 30). The zoom goes by the frame time already.
 * No other script uses the function. MAP_SPEED=0 = as before. Hook: tools/call_hooks.py. */
/* The mouse is not a stick: with it the map goes as far as the hand did, whatever the frame rate, and stops when it stops. Its counts come
 * from cellPad.c (ps3_map_mouse), which holds the stick that way meanwhile: so the game knows that the map moves, and its speed wanted
 * tells the visible width (/ 0.04) and which of its axes are across and up. */
extern "C" int ps3_map_mouse(float* x, float* y, float* sx, float* sy);
static void map_by_mouse(uint32_t a)
{
    float x, y, sx, sy; if (!ps3_map_mouse(&x, &y, &sx, &sy)) return;
    static float full = 0.f, ax = 1.f, ay = -1.f; static uint32_t up = 1; static int said = 0;
    const float w[3] = { rdf(a + 0x20), rdf(a + 0x24), rdf(a + 0x28) }, m = std::fmax(std::fabs(w[0]), std::fmax(std::fabs(w[1]), std::fabs(w[2])));
    static float lx = 0.f, ly = 0.f; static int same = 0;   /* the speed wanted follows the stick some frames later */
    same = sx * lx + sy * ly > 0.9f ? same + 1 : 0; lx = sx; ly = sy;
    if (m > 1e-5f && m < 1e5f) {
        full = m > full || full > 4.f * m ? m : full + (m - full) * 0.05f;
        if (same > 8 && std::fabs(sx) > 0.9f && std::fabs(sy) < 0.4f && std::fabs(w[0]) > 0.7f * m) ax = w[0] * sx > 0.f ? 1.f : -1.f;
        if (same > 8 && std::fabs(sy) > 0.9f && std::fabs(sx) < 0.4f && std::fabs(w[0]) < 0.5f * m) { up = std::fabs(w[1]) >= std::fabs(w[2]) ? 1 : 2; ay = w[up] * sy > 0.f ? 1.f : -1.f; }
    }
    if (said < 12 && m > 1e-5f) { said++; fprintf(stderr, "[map] mouse %.4f %.4f way %.2f %.2f wanted %.3f %.3f %.3f width %.1f\n", x, y, sx, sy, w[0], w[1], w[2], full * 25.f); }
    if (!(full > 0.f)) return;
    for (uint32_t i = 0; i < 12; i += 4) { wf(a + i, 0.f); wf(a + 0x10 + i, 0.f); }
    wf(a, x * full * 25.f * ax); wf(a + 4 * up, y * full * 25.f * ay);
}
void func_00391688_game(ppu_context*);
void func_00391688(ppu_context* ctx)   /* r4: +0 answer, +10 speed now, +20 speed wanted, +30 frame time, +40 limits */
{
    static const bool on = [] { const char* e = getenv("MAP_SPEED"); return !e || *e != '0'; }(); static float last = 1.f;
    const uint32_t a = (uint32_t)ctx->gpr[4]; float k = rdf(a + 0x30) * 30.f;
    if (!on || !(k > 0.f)) { func_00391688_game(ctx); return; }
    if (k > 2.f) k = 2.f;   /* a hitch: no jump */
    for (uint32_t i = 0; i < 16; i += 4) wf(a + 0x10 + i, rdf(a + 0x10 + i) / last);
    func_00391688_game(ctx); drain(ctx);
    for (uint32_t i = 0; i < 16; i += 4) wf(a + i, rdf(a + i) * k);
    last = k; map_by_mouse(a);
}
