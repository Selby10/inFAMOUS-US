#include "rsx_rt_light.h"
#include "rsx_fp_decompiler.h"
#include <vector>
#include <unordered_map>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <algorithm>

namespace {
struct Rec { uint64_t key; float c[16]; uint32_t pass; };
struct Cfg { int init = 0, on = 0, shadow = 0; uint32_t size = 1024; int logs = 6; } g;
bool s_sun_ok = false; double s_sun[3] = {0, 0, -1}; int s_agree = 0; double s_last[3] = {0, 0, 0}; bool s_locked = false;
std::vector<Rec> s_g, s_s;
uint32_t s_frame = 0xFFFFFFFFu;
int s_logged = 0;
uint32_t s_since = 0;

void cfg() {
    if (g.init) return; g.init = 1;
    const char* e = getenv("RT_LIGHT"); g.on = e && atoi(e) > 0;
    e = getenv("RT_SHADOW"); g.shadow = e ? atoi(e) : 0; if (g.shadow < 0 || g.shadow > 4) g.shadow = 0;   /* the mode number itself */
    if ((e = getenv("RT_LIGHT_SIZE"))) g.size = (uint32_t)atoi(e);
    if ((e = getenv("RT_LIGHT_LOG"))) g.logs = atoi(e);
}

bool inv4(const double a[16], double o[16]) {
    double m[4][8];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { m[r][c] = a[r * 4 + c]; m[r][4 + c] = r == c; }
    for (int i = 0; i < 4; i++) {
        int p = i; for (int r = i + 1; r < 4; r++) if (fabs(m[r][i]) > fabs(m[p][i])) p = r;
        if (fabs(m[p][i]) < 1e-12) return false;
        if (p != i) for (int c = 0; c < 8; c++) { double t = m[i][c]; m[i][c] = m[p][c]; m[p][c] = t; }
        double d = 1.0 / m[i][i]; for (int c = 0; c < 8; c++) m[i][c] *= d;
        for (int r = 0; r < 4; r++) if (r != i) { double f = m[r][i]; if (f != 0) for (int c = 0; c < 8; c++) m[r][c] -= f * m[i][c]; }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) o[r * 4 + c] = m[r][4 + c];
    return true;
}
/* constants (4 columns, 4 floats each) -> row-major 4x4: M[r][k] = consts[k*4 + r] */
void rows(const float* c, double m[16]) { for (int r = 0; r < 4; r++) for (int k = 0; k < 4; k++) m[r * 4 + k] = c[k * 4 + r]; }

struct Sol { double d[3]; double n0, n1; double L[16]; };

void solve() {
    std::unordered_map<uint64_t, std::vector<int>> gm;
    for (int i = 0; i < (int)s_g.size(); i++) gm[s_g[i].key].push_back(i);
    std::vector<Sol> sols; int matched_keys = 0, shadow_with_match = 0;
    for (const Rec& s : s_s) {
        auto it = gm.find(s.key); if (it == gm.end()) continue;
        shadow_with_match++;
        double S[16]; rows(s.c, S);
        int n = 0;
        for (int gi : it->second) {
            if (n++ >= 8) break;
            double M[16]; rows(s_g[gi].c, M);       /* object -> camera-relative world (3x4 plus 0 0 0 1) */
            M[12] = M[13] = M[14] = 0; M[15] = 1;
            double Mi[16]; if (!inv4(M, Mi)) continue;
            Sol so;
            for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { double v = 0; for (int k = 0; k < 4; k++) v += S[r * 4 + k] * Mi[k * 4 + c]; so.L[r * 4 + c] = v; }
            const double* a = so.L; const double* b = so.L + 4;
            double x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
            double l = sqrt(x * x + y * y + z * z); if (l < 1e-18) continue;
            so.d[0] = x / l; so.d[1] = y / l; so.d[2] = z / l;
            if (so.d[2] > 0) { so.d[0] = -so.d[0]; so.d[1] = -so.d[1]; so.d[2] = -so.d[2]; }
            so.n0 = sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); so.n1 = sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
            sols.push_back(so);
        }
    }
    (void)matched_keys;
    if (s_logged < g.logs) fprintf(stderr, "[RT-LIGHT] frame %u: %zu shadow draws, %zu G-buffer rigid draws, %d shadow draws matched a mesh, %zu candidate light matrices\n",
            s_frame, s_s.size(), s_g.size(), shadow_with_match, sols.size());
    if (sols.empty()) return;
    /* dominant direction: histogram on a 0.04 grid, then count everything within ~3 degrees of the winner */
    std::unordered_map<long long, int> h;
    for (auto& s : sols) h[((long long)llround(s.d[0] * 25) * 1000 + llround(s.d[1] * 25)) * 1000 + llround(s.d[2] * 25)]++;
    long long bk = 0; int bc = 0; for (auto& kv : h) if (kv.second > bc) { bc = kv.second; bk = kv.first; }
    const Sol* best = nullptr;
    for (auto& s : sols) if (((long long)llround(s.d[0] * 25) * 1000 + llround(s.d[1] * 25)) * 1000 + llround(s.d[2] * 25) == bk) { best = &s; break; }
    double md[3] = {0, 0, 0}; int cnt = 0;
    for (auto& s : sols) { double dt = s.d[0] * best->d[0] + s.d[1] * best->d[1] + s.d[2] * best->d[2]; if (dt > 0.9986) { for (int i = 0; i < 3; i++) md[i] += s.d[i]; cnt++; } }
    double ml = sqrt(md[0] * md[0] + md[1] * md[1] + md[2] * md[2]); for (int i = 0; i < 3; i++) md[i] /= ml;
    if (cnt >= 3) {   /* a real cluster: remember it; two agreeing solves in a row lock it (the sun only moves with the clock) */
        const double dt = md[0] * s_last[0] + md[1] * s_last[1] + md[2] * s_last[2];
        if (dt > 0.9997) ++s_agree; else s_agree = 0;
        for (int i = 0; i < 3; i++) s_last[i] = md[i];
        const double drift = md[0] * s_sun[0] + md[1] * s_sun[1] + md[2] * s_sun[2];
        if (s_locked && drift < 0.999) { s_locked = false; fprintf(stderr, "[RT-LIGHT] sun moved -- re-checking (keeping the old direction until the new one is confirmed)%c", 10); }
        if (!s_sun_ok || s_agree >= 4) {   /* first real cluster is used at once; after that only a confirmed one replaces it */
            for (int i = 0; i < 3; i++) s_sun[i] = md[i];
            s_sun_ok = true;
        }
        if (s_agree >= 4 && !s_locked) { s_locked = true; fprintf(stderr, "[RT-LIGHT] sun direction locked: (%.4f, %.4f, %.4f) -- capture now runs 1 frame in 600%c", md[0], md[1], md[2], 10); }
    }
    if (s_logged < g.logs)
    fprintf(stderr, "[RT-LIGHT]   dominant light direction (camera-relative world, pointing from the light down to the ground): (%.4f, %.4f, %.4f)  elevation %.1f deg  support %d of %zu (%.0f%%)\n",
            md[0], md[1], md[2], asin(-md[2]) * 57.29578, cnt, sols.size(), 100.0 * cnt / sols.size());
    /* scale classes inside the dominant cluster: different cascades differ in scale (and offset) */
    std::unordered_map<long long, std::pair<int, Sol>> cls;
    for (auto& s : sols) { double dt = s.d[0] * md[0] + s.d[1] * md[1] + s.d[2] * md[2]; if (dt < 0.9986) continue;
        long long k = llround(log2(s.n0) * 8); auto& e = cls[k]; if (!e.first++) e.second = s; }
    if (s_logged < g.logs) for (auto& kv : cls) if (kv.second.first >= 3) {
        const double* L = kv.second.second.L;
        fprintf(stderr, "[RT-LIGHT]   cascade scale |row0|=%.3e |row1|=%.3e  (%d matches)  rows: [%.3e %.3e %.3e %.3e] [%.3e %.3e %.3e %.3e] [%.3e %.3e %.3e %.3e] [%.3e %.3e %.3e %.3e]\n",
                kv.second.second.n0, kv.second.second.n1, kv.second.first,
                L[0], L[1], L[2], L[3], L[4], L[5], L[6], L[7], L[8], L[9], L[10], L[11], L[12], L[13], L[14], L[15]);
    }
}
}

/* Frames whose draws are matched up to find the sun: 1 in 8 until locked, then 1 in 600. (Matching every frame made
 * the start crawl: the mesh keys are read back from upload memory, which is very slow for the CPU.) */
static bool keyframe(uint32_t frame) { return frame % 600u == 0u || (!s_locked && frame % 8u == 0u); }

static void flush() {
    if (s_frame != 0xFFFFFFFFu && !s_g.empty() && !s_s.empty() && keyframe(s_frame)) { solve(); s_logged++; }
    s_g.clear(); s_s.clear();
}

extern "C" int rsx_rt_light_enabled(void) { cfg(); return g.on || g.shadow; }
/* should this frame's draws be captured? always until the sun is locked, then one frame in 600 */
extern "C" int rsx_rt_light_active(uint32_t frame) {
    cfg(); if (!g.on && !g.shadow) return 0;
    if (frame != s_frame) { flush(); s_frame = frame; }
    return rsx_rt_light_casters() || keyframe(frame);
}
extern "C" int rsx_rt_light_sun(float to_light[3]) {   /* unit vector from the ground towards the light, camera-relative world */
    cfg(); if (!s_sun_ok) return 0;
    to_light[0] = (float)-s_sun[0]; to_light[1] = (float)-s_sun[1]; to_light[2] = (float)-s_sun[2];
    return 1;
}
extern "C" int rsx_rt_light_shadow_mode(void) { cfg(); return g.shadow; }
extern "C" uint32_t rsx_rt_light_size(void) { cfg(); return g.size; }

extern "C" void rsx_rt_light_note(uint32_t frame, uint64_t key, int is_shadow, const float c16[16], uint32_t pass)
{
    cfg(); if (!g.on && !g.shadow) return;
    if (frame != s_frame) {
        flush();
        s_frame = frame;
    }
    std::vector<Rec>& v = is_shadow ? s_s : s_g;
    if (v.size() >= 16384) return;
    Rec r; r.key = key; r.pass = pass; memcpy(r.c, c16, sizeof r.c); v.push_back(r);
}

extern "C" int rsx_rt_light_needs_keys(uint32_t frame) { return keyframe(frame); }

/* RT_CASTERS (default on with RT_SHADOW): the game's shadow-pass draws join the ray traced scene, so things out of view
 * keep casting. */
extern "C" int rsx_rt_light_casters(void) {
    static int v = -1;
    if (v < 0) { cfg(); const char* e = getenv("RT_CASTERS"); v = g.shadow && !(e && *e == '0');
                 if (g.shadow) fprintf(stderr, "[RT-CAST] off-screen shadow casters %s%c", v ? "on" : "off (RT_CASTERS=0)", 10); }
    return v;
}

/* shadow clip -> camera-relative world for one shadow pass of this frame: L = S * inverse(M) over meshes also seen in the
 * G-buffer; the value most pairings agree on (and whose light direction is the sun's) wins. */
extern "C" int rsx_rt_light_pass_inverse(uint32_t pass, float out[16]) {
    static uint32_t c_frame = 0xFFFFFFFFu;
    static std::unordered_map<uint32_t, std::pair<int, std::vector<float>>> cache;
    if (c_frame != s_frame) { cache.clear(); c_frame = s_frame; }
    auto hit = cache.find(pass);
    if (hit != cache.end()) { if (hit->second.first) memcpy(out, hit->second.second.data(), 64); return hit->second.first; }
    auto& e = cache[pass]; e.first = 0;
    static int said = 0;
    int in_pass = 0, matched = 0, cand = 0, agree = 0;
    auto say = [&](const char* why) {
        if (said < 200 && (said < 12 || s_frame % 120u == 0u)) {
            said++;
            fprintf(stderr, "[RT-CAST] pass %u frame %u: %s (sun %d, shadow draws %zu of which this pass %d, scene draws %zu, distinct %d x %d, agreeing %d)%c",
                    pass, s_frame, why, (int)s_sun_ok, s_s.size(), in_pass, s_g.size(), matched, cand, agree, 10);
        }
    };
    for (const Rec& s : s_s) in_pass += s.pass == pass;
    if (!s_sun_ok) { say("sun not known yet"); return 0; }
    /* Which shadow draw is which scene draw is not known (the passes use different vertex data), so try every pairing of
     * their distinct matrices: the true light matrix turns up once per shared object, wrong pairings scatter. */
    struct M4 { double m[16]; };
    auto distinct = [](const std::vector<Rec>& v, int only_pass, uint32_t which, size_t cap) {
        std::vector<const Rec*> u, out;
        std::unordered_map<uint64_t, int> seen;
        for (const Rec& r : v) {
            if (only_pass && r.pass != which) continue;
            uint64_t h = 1469598103934665603ull; uint32_t w[16]; memcpy(w, r.c, sizeof w);
            for (int i = 0; i < 16; i++) { h ^= w[i]; h *= 1099511628211ull; }
            if (seen.emplace(h, 1).second) u.push_back(&r);
        }
        const size_t step = u.size() > cap ? (u.size() + cap - 1) / cap : 1;
        for (size_t i = 0; i < u.size(); i += step) out.push_back(u[i]);
        return out;
    };
    static std::vector<M4> mi; static uint32_t mi_frame = 0xFFFFFFFFu;   /* inverse object matrices, once per frame */
    if (mi_frame != s_frame) {
        mi.clear(); mi_frame = s_frame;
        for (const Rec* r : distinct(s_g, 0, 0, 500)) {
            double M[16]; rows(r->c, M); M[12] = M[13] = M[14] = 0; M[15] = 1;
            M4 v; if (inv4(M, v.m)) mi.push_back(v);
        }
    }
    const std::vector<const Rec*> sh = distinct(s_s, 1, pass, 160);
    matched = (int)sh.size(); cand = (int)mi.size();   /* in the log: distinct shadow / scene matrices tried */
    static std::vector<M4> sols; sols.clear();
    std::unordered_map<uint64_t, std::pair<int, int>> bins;   /* rounded matrix -> (votes, one solution) */
    for (const Rec* r : sh) {
        double S[16]; rows(r->c, S);
        for (const M4& o : mi) {
            M4 so;
            for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) so.m[i * 4 + j] = S[i * 4] * o.m[j] + S[i * 4 + 1] * o.m[4 + j] + S[i * 4 + 2] * o.m[8 + j] + S[i * 4 + 3] * o.m[12 + j];
            const double* a = so.m; const double* b = so.m + 4;
            const double x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
            const double l2 = x * x + y * y + z * z, d = x * s_sun[0] + y * s_sun[1] + z * s_sun[2];
            if (!(l2 > 1e-36) || d * d < 0.996 * l2) continue;   /* not looking along the sun */
            const double n0 = sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
            uint64_t h = 1469598103934665603ull;
            const long long q[4] = { llround(a[3] * 100), llround(b[3] * 100), llround(so.m[11] * 100), llround(log2(n0) * 16) };
            for (long long v : q) { h ^= (uint64_t)v; h *= 1099511628211ull; }
            auto& bin = bins[h]; if (!bin.first++) bin.second = (int)sols.size();
            sols.push_back(so);
        }
    }
    std::vector<std::pair<int, int>> top;
    for (auto& kv : bins) if (kv.second.first >= 2) top.push_back(kv.second);
    std::sort(top.begin(), top.end(), [](const std::pair<int, int>& p, const std::pair<int, int>& q) { return p.first > q.first; });
    if (top.size() > 8) top.resize(8);
    int best = -1, bn = 0;
    for (const auto& t : top) {   /* recount with a tolerance, so a value on a rounding edge is not split in two */
        const double* a = sols[t.second].m;
        const double sc = sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        int n = 0;
        for (const M4& o : sols) {
            bool same = true;
            for (int r = 0; r < 3 && same; r++) for (int c = 0; c < 4; c++)
                if (fabs(o.m[r * 4 + c] - a[r * 4 + c]) > (c == 3 ? 0.01 : 0.003 * sc)) { same = false; break; }
            n += same;
        }
        if (n > bn) { bn = n; best = t.second; }
    }
    agree = bn;
    /* Camera-relative, a cascade's matrix barely changes from one frame to the next. So a pass with too few agreeing
     * pairings takes a pairing that agrees with a recent good matrix, or else that matrix itself: a shadow a few
     * centimetres off for a frame or two, instead of one that blinks out. */
    struct Last { double m[16]; uint32_t frame; int used; };
    static Last last[8]; static uint32_t n_fresh = 0, n_near = 0, n_old = 0, n_lost = 0, told = 0;
    static uint32_t ord_frame = 0xFFFFFFFFu; static int ord = 0;
    if (ord_frame != s_frame) { ord_frame = s_frame; ord = 0; }
    const int slot = ord++ & 7;
    auto close_to = [](const double* o, const double* a, double tt) {
        const double sc = sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        for (int r = 0; r < 3; r++) for (int c = 0; c < 4; c++)
            if (fabs(o[r * 4 + c] - a[r * 4 + c]) > (c == 3 ? tt : 0.003 * sc)) return false;
        return true;
    };
    const double* use = nullptr; int keep = -1;
    if (best >= 0 && bn >= 3) { use = sols[best].m; keep = slot; n_fresh++; say("placed"); }
    else {
        for (int k = 0; k < 8 && !use; k++) {
            if (!last[k].used || s_frame - last[k].frame > 30u) continue;
            for (const M4& o : sols) if (close_to(o.m, last[k].m, 0.03)) { use = o.m; keep = k; n_near++; break; }
        }
        if (!use && last[slot].used && s_frame - last[slot].frame <= 10u) { use = last[slot].m; n_old++; }
    }
    if (s_frame / 300u != told) {
        told = s_frame / 300u;
        fprintf(stderr, "[RT-CAST] shadow passes so far: %u placed, %u placed from the recent matrix, %u reused it, %u lost%c", n_fresh, n_near, n_old, n_lost, 10);
    }
    if (!use) { n_lost++; say(sols.empty() ? "no matrix points along the sun" : "no three pairings agree"); return 0; }
    double inv[16]; if (!inv4(use, inv)) { say("matrix cannot be inverted"); return 0; }
    if (keep >= 0) { memmove(last[keep].m, use, sizeof last[keep].m); last[keep].frame = s_frame; last[keep].used = 1; }
    e.second.resize(16);
    for (int i = 0; i < 16; i++) out[i] = e.second[i] = (float)inv[i];
    e.first = 1;
    return 1;
}

/* ---- street lamps (RT_LAMPS) ------------------------------------------------------------------------------- */
namespace {
struct Lamp { float v[16]; };
Lamp s_pend[64], s_cur[64]; int s_npend = 0, s_ncur = 0, s_stale = 0;

/* one lighting program -> one lamp, or false (sun passes, particles, anything else) */
bool lamp_parse(const uint8_t* uc, Lamp* out)
{
    static rsx_fp_constant_block cb;
    const int n = rsx_fp_collect_constants(uc, 4096, &cb);
    if (n <= 0) return false;
    Lamp l; memset(&l, 0, sizeof l);
    bool have_pos = false, have_reach = false, have_col = false, have_axis = false, axis_marked = false;
    for (int i = 0; i < n; i++) {
        float c[4]; memcpy(c, cb.values[i], 16);
        if (c[1] == c[2] && c[2] == c[3] && c[1] > 10.0f && c[1] < 100000.0f && c[0] > 0.0f && c[0] < 1.0f) {   /* 1/falloff, reach x3 */
            l.v[3] = c[1]; l.v[7] = c[0]; have_reach = true;
        } else if (c[3] == 1.0f && fabsf(c[0]) + fabsf(c[1]) + fabsf(c[2]) > 10.0f) {
            memcpy(l.v, c, 12); have_pos = true;
        } else if (c[0] < -0.5f && c[1] > 0.0f && c[1] < 1.0f && c[2] > 1.0f && fabsf(c[3]) < 1e-20f) {       /* cone: -scale, cos outer */
            l.v[11] = c[1]; l.v[12] = -c[0];
        } else if (fabsf(c[3]) < 1e-20f && fabsf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2] - 1.0f) < 0.01f && !(c[0] == 1.0f || c[1] == 1.0f || c[2] == 1.0f)) {
            const bool marked = std::signbit(c[3]);           /* the cone axis is the one written with w = -0 */
            if (!have_axis || (marked && !axis_marked)) { memcpy(l.v + 8, c, 12); have_axis = true; axis_marked = marked; }
        } else if (c[3] == 0.0f && c[0] > 0.05f && c[1] > 0.05f && c[2] > 0.05f && c[0] < 40.0f && c[1] < 40.0f && c[2] < 40.0f &&
                   !(c[0] > 0.21f && c[0] < 0.22f && c[1] > 0.71f && c[1] < 0.72f)) {                        /* not the luma weights */
            memcpy(l.v + 4, c, 12); have_col = true;
        }
    }
    if (!have_pos || !have_reach) return false;
    if (!have_col) l.v[4] = l.v[5] = l.v[6] = 1.0f;
    if (!have_axis) l.v[12] = 0.0f;
    *out = l;
    return true;
}
}

extern "C" int rsx_rt_light_lamps_mode(void)
{
    static int m = -1;
    if (m < 0) { const char* e = getenv("RT_LAMPS"); m = e ? atoi(e) : 0; if (m < 0 || m > 3) m = 0; }
    return m;
}

extern "C" void rsx_rt_light_lamp_note(const uint8_t* uc, uint32_t hash)
{
    /* parsed once per program (the hash covers the inline constants) */
    static struct { uint32_t hash; int ok; Lamp l; } memo[512];
    auto& m = memo[hash & 511u];
    if (m.hash != hash) { m.hash = hash; m.ok = lamp_parse(uc, &m.l) ? 1 : 0; }
    if (!m.ok || s_npend >= 64) return;
    for (int i = 0; i < s_npend; i++)
        if (fabsf(s_pend[i].v[0] - m.l.v[0]) + fabsf(s_pend[i].v[1] - m.l.v[1]) + fabsf(s_pend[i].v[2] - m.l.v[2]) < 1.0f) return;
    s_pend[s_npend++] = m.l;
}

extern "C" int rsx_rt_light_lamps_take(float* out, int max)
{
    if (s_npend) { memcpy(s_cur, s_pend, sizeof(Lamp) * s_npend); s_ncur = s_npend; s_npend = 0; s_stale = 0; }
    else if (++s_stale > 2) s_ncur = 0;
    const int n = s_ncur < max ? s_ncur : max;
    memcpy(out, s_cur, sizeof(Lamp) * n);
    { static unsigned f = 0; if ((f++ % 600u) == 0u) fprintf(stderr, "[RT-LAMP] %d lamps in view%c", n, 10); }
    return n;
}
