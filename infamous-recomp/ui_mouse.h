/* Included by stubs.cpp, after save_menu.h: a mouse pointer for the game's own menu pages.
 *
 * A page (the pause menu, Saved Data, ...) hands its buttons to one virtual function every frame. Before it does, the pointer is laid
 * over the page's rows here: the row under a pointer that moved gets the highlight, in the way the game gives it. cellPad.c turns
 * the click into Cross (or into Right, for a row that has nothing but left and right) and the right button into Circle.
 *   page: +2C4 rows {objects, number}, +2D4 what its buttons do {kind 0 = go to, buttons, from, to}, +2E4 the highlighted row.
 *   A row has no place of its own. Its texts have: bone (+60) of the page's list of matrices (+F8) and an offset from it (+90), which is the
 *   middle of the text. The page is drawn in units of a 1280x720 picture with 0,0 in the middle and y upwards.
 * All pages are in memory all the time, and the same ids are in more than one: only texts of the page's own group count (+20 of an object's
 * record). Which text belongs to which row: the pages of the pause menu give every row the same number of bones (PAGES, from core.xpp);
 * the powers are icons (POWERS). Other pages: the column of texts that has as many lines as the page has rows. A page where nothing
 * fits keeps the steps of before, sideways too (cellPad.c). UI_MOUSE=0 disables. Log: "[uimouse]". */
extern "C" { extern volatile float g_uim_x, g_uim_y; extern volatile int g_uim_on, g_uim_hit, g_uim_side; extern volatile long g_uim_moves; extern volatile unsigned long long g_uim_ms; }
void func_00498BC8(ppu_context*);
namespace ui_mouse {
struct Text { uint32_t oid, parent, group; int bone; float x, y, h, w; };   /* the middle */
struct Row { uint32_t oid; float x, y, h, w; };
/* US disc: page, bone of the first row's first text, bones a row has, how many of them are the row's own texts */
struct Page { uint32_t oid; int first, stride, own; };
const Page PAGES[] = { { 0x0008C, 4, 4, 2 }, { 0x19E9C, 4, 4, 2 } /* saves */, { 0x1A226, 4, 6, 3 } /* options */, { 0x19F2A, 6, 7, 2 } /* dead drops */ };
/* The powers page: a strip of icons, 68.2 apart, in the order "right" goes through them, and under it the stages of the power that is
 * highlighted (or whose stage is): a column on the left (good), one on the right (evil), or a single one (measured on a picture of the page) */
const uint32_t P_PAGE = 0x1AC8E, P_FIRST = 0x1C0DF, UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8, BACK = 0x10000000u;
const uint32_t STAGE_L[3] = { 0x1C169, 0x1C166, 0x1C162 }, STAGE_R[3] = { 0x1C161, 0x1C16C, 0x1C164 }, STAGE_ONE[3] = { 0x1C163, 0x1C16A, 0x1C16B };   /* their texts */
const float STRIP_Y = 235.f, STRIP_STEP = 68.2f, STAGE_Y = 34.f, STAGE_STEP = 66.f;
const uint32_t TEXT = 0x1D4, LISTS = 0x10000 - 24468;   /* the kind of a text; the world's lists of objects by kind */
int s_list = -1; std::vector<Text> s_texts; std::vector<Row> s_rows; uint32_t s_page, s_told[24]; int s_told_n; long s_seen; float s_x = 1e9f, s_y;

inline uint32_t rd(uint32_t a) { return vm_read32(a); }
inline float rf(uint32_t a) { const uint32_t u = vm_read32(a); float f; std::memcpy(&f, &u, 4); return f; }
inline bool ok(uint32_t p) { return p >= 0x10000u && p < 0xD0000000u && !(p & 3); }
inline uint32_t rec(uint32_t o) { const uint32_t a = ok(o) ? rd(o + 0x14) : 0; return ok(a) ? a : 0; }
inline uint32_t oid_of(uint32_t o) { const uint32_t r = ok(o) ? rd(o + 0x14) : 0; return ok(r) ? rd(r + 0xC) : 0xFFFFFFFFu; }
uint32_t world(ppu_context* c) { const uint32_t t = rd((uint32_t)c->gpr[2] - 0x7D74); return ok(t) ? rd(t - 0x7FF8) : 0; }
bool matrix(uint32_t parent, int bone, float m[4][3])   /* of a bone of an object */
{
    const uint32_t J = ok(parent) ? rd(parent + 0xF8) : 0; if (!ok(J) || bone < -1 || bone > 1024) return false;
    for (uint32_t r = 0; r < 4; r++) for (uint32_t i = 0; i < 3; i++) m[r][i] = rf(J + (uint32_t)(bone + 1) * 64 + r * 16 + i * 4);
    return true;
}
void texts(ppu_context* c)   /* all texts that are shown */
{
    s_texts.clear(); const uint32_t W = world(c); if (!ok(W)) return;
    auto kind = [](uint32_t o) { const uint32_t r = ok(o) && pm_readable(o, 0x110) ? rd(o + 0x14) : 0; return ok(r) && pm_readable(r, 16) ? rd(r) : 0u; };
    if (s_list < 0) {
        if (kind(rd(W + LISTS + TEXT * 8)) == TEXT) s_list = (int)TEXT;
        else for (int i = 0; i < 0x2E0 && s_list < 0; i++) if (kind(rd(W + LISTS + (uint32_t)i * 8)) == TEXT) s_list = i;
        if (s_list < 0) return;
        std::fprintf(stderr, "[uimouse] texts are list %X\n", s_list);
    }
    int n = 0;
    for (uint32_t o = rd(W + LISTS + (uint32_t)s_list * 8); ok(o) && n < 2000; o = rd(o + 0x38), n++) {
        bool hidden = false; int up = 0; for (uint32_t p = o; ok(p) && up < 32; p = rd(p + 0x1C), up++) if (vm_read8(p + 0x58)) { hidden = true; break; }
        if (hidden) continue;
        Text t; t.oid = oid_of(o); t.parent = rd(o + 0x1C); float m[4][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, 0 } };
        t.group = rec(o) ? rd(rec(o) + 0x20) : 0; t.bone = (int)rd(o + 0x60);
        if (vm_read8(o + 0x64) && ok(t.parent) && !matrix(t.parent, t.bone, m)) continue;
        const float lx = rf(o + 0x90), ly = rf(o + 0x94);
        t.x = m[3][0] + lx * m[0][0] + ly * m[1][0]; t.y = m[3][1] + lx * m[0][1] + ly * m[1][1];
        t.h = 42.f * std::sqrt(m[1][0] * m[1][0] + m[1][1] * m[1][1]); t.w = rf(o + 0xC0) * std::sqrt(m[0][0] * m[0][0] + m[0][1] * m[0][1]);
        if (!(t.w > 40.f && t.w < 1280.f)) t.w = 500.f;
        if (t.x > -700.f && t.x < 700.f && t.y > -400.f && t.y < 400.f && t.h > 4.f) s_texts.push_back(t);
    }
}
std::vector<uint32_t> order(uint32_t page)   /* the rows up and down lead to, from the top */
{
    const uint32_t a = rd(page + 0x2D4), n = rd(page + 0x2D8), I = rd(page + 0x2C4), ni = rd(page + 0x2C8); std::vector<uint32_t> own, r; std::vector<std::pair<uint32_t, uint32_t>> down;
    if (!ok(a) || n > 200 || !ok(I) || ni > 64) return r;
    for (uint32_t i = 0; i < ni; i++) own.push_back(oid_of(rd(I + i * 4)));
    for (uint32_t i = 0; i < n; i++) if (rd(a + i * 16) == 0 && rd(a + i * 16 + 4) == 2) down.push_back({ rd(a + i * 16 + 8), rd(a + i * 16 + 12) });
    if (down.empty()) return r;
    auto next = [&](uint32_t o) { for (auto& d : down) if (d.first == o) return d.second; return 0xFFFFFFFFu; };
    uint32_t top = 0xFFFFFFFFu;
    for (uint32_t o : own) { if (next(o) == 0xFFFFFFFFu) continue; bool led = false; for (auto& d : down) led |= d.second == o; if (!led) { top = o; break; } }
    if (top == 0xFFFFFFFFu) for (uint32_t o : own) if (next(o) != 0xFFFFFFFFu) { top = o; break; }   /* round and round: the page's first */
    for (uint32_t o = top; o != 0xFFFFFFFFu && r.size() < 64 && std::find(r.begin(), r.end(), o) == r.end(); o = next(o)) r.push_back(o);
    return r;
}
uint32_t item(uint32_t page, uint32_t i) { const uint32_t o = rd(rd(page + 0x2C4) + i * 4); return ok(o) ? o : 0; }
uint32_t leads(uint32_t page, uint32_t from, uint32_t button)   /* the row this button goes to from there, 0 = none */
{
    const uint32_t a = rd(page + 0x2D4), n = rd(page + 0x2D8); if (!ok(a) || n > 4000) return 0;
    for (uint32_t i = 0; i < n; i++) if (rd(a + i * 16) == 0 && rd(a + i * 16 + 8) == from && (rd(a + i * 16 + 4) & button)) return rd(a + i * 16 + 12);
    return 0;
}
std::vector<uint32_t> s_strip; uint32_t s_power;   /* the icons, left to right; the one whose stages are shown */
bool in_strip(uint32_t o) { return std::find(s_strip.begin(), s_strip.end(), o) != s_strip.end(); }
bool powers(uint32_t page, uint32_t ni, uint32_t group)
{
    s_strip.clear(); for (uint32_t o = P_FIRST; o && s_strip.size() < 32 && !in_strip(o); o = leads(page, o, RIGHT)) s_strip.push_back(o);
    if (s_strip.size() < 4) return false;
    for (size_t i = 0; i < s_strip.size(); i++) s_rows.push_back({ s_strip[i], ((float)i - (float)(s_strip.size() - 1) * 0.5f) * STRIP_STEP, STRIP_Y, 70.f, 68.f });
    const uint32_t f = rd(page + 0x2E4); s_power = in_strip(f) ? f : leads(page, f, BACK); if (!in_strip(s_power)) return true;
    std::vector<uint32_t> st, head; for (uint32_t i = 0; i < ni; i++) { const uint32_t o = oid_of(item(page, i)); if (!in_strip(o) && leads(page, o, BACK) == s_power) st.push_back(o); }
    for (uint32_t o : st) { const uint32_t up = leads(page, o, UP); if (!up || in_strip(up) || std::find(st.begin(), st.end(), up) == st.end()) head.push_back(o); }   /* the top of each column */
    for (uint32_t h : head) {
        int side = 0; const auto has = [&](uint32_t o) { return std::find(st.begin(), st.end(), o) != st.end(); };
        for (uint32_t o = h, k = 0; o && has(o) && k < 3; o = leads(page, o, DOWN), k++) { if (has(leads(page, o, RIGHT))) side = -1; else if (has(leads(page, o, LEFT))) side = 1; }
        if (!side) {   /* alone: where its texts are shown */
            int l = 0, e = 0, one = 0; for (const Text& t : s_texts) if (t.group == group) for (int k = 0; k < 3; k++) { l += t.oid == STAGE_L[k]; e += t.oid == STAGE_R[k]; one += t.oid == STAGE_ONE[k]; }
            if (!l && !e && !one) continue;
            side = one >= l && one >= e ? 2 : l >= e ? -1 : 1;
        }
        int k = 0; for (uint32_t o = h; o && has(o) && k < 3; o = leads(page, o, DOWN), k++) s_rows.push_back({ o, side == 2 ? 170.f : 290.f * (float)side, STAGE_Y - STAGE_STEP * (float)k, 50.f, side == 2 ? 250.f : 270.f });
    }
    return true;
}
const char* rows(uint32_t page)
{
    s_rows.clear(); const uint32_t I = rd(page + 0x2C4), ni = rd(page + 0x2C8), id = oid_of(page), group = rec(page) ? rd(rec(page) + 0x20) : 0; if (!ok(I) || !ni || ni > 200) return "no rows";
    if (id == P_PAGE) return powers(page, ni, group) ? "powers" : "powers not recognised";
    for (const Page& p : PAGES) if (p.oid == id) {
        for (uint32_t i = 0; i < ni; i++) {
            const uint32_t o = item(page, i), at = rec(o) ? rd(rec(o) + 0x64) : 0; if (at < 1 || at > 16) continue;   /* its number, from 1 */
            float x0 = 1e9f, x1 = -1e9f, y = -1e9f;
            for (const Text& t : s_texts) { const int k = t.bone - p.first - (int)(at - 1) * p.stride; if (t.group != group || t.parent != page || k < 0 || k >= p.own) continue;
                x0 = std::fmin(x0, t.x - t.w * 0.5f); x1 = std::fmax(x1, t.x + t.w * 0.5f); y = std::fmax(y, t.y); }   /* the upper one: the details of a save hang below */
            if (y > -1e8f) s_rows.push_back({ oid_of(o), (x0 + x1) * 0.5f, y, 42.f, x1 - x0 });
        }
        if (!s_rows.empty()) return "known";
    }
    const std::vector<uint32_t> o = order(page); if (o.size() < 2) return "not a list";
    for (size_t i = 0; i < s_texts.size(); i++) {   /* the column of each text */
        if (s_texts[i].group != group) continue;
        std::vector<Text> c; for (const Text& t : s_texts) if (t.group == group && t.parent == s_texts[i].parent && std::fabs(t.x - s_texts[i].x) < 3.f) { bool had = false; for (Text& u : c) had |= std::fabs(u.y - t.y) < 6.f; if (!had) c.push_back(t); }
        if (c.size() != o.size()) continue;
        std::sort(c.begin(), c.end(), [](const Text& a, const Text& b) { return a.y > b.y; });
        for (size_t k = 0; k < c.size(); k++) s_rows.push_back({ o[k], c[k].x, c[k].y, c[k].h, c[k].w });
        return "column";
    }
    return "not recognised";
}
void tell(uint32_t page, const char* how)   /* once for each page */
{
    const uint32_t I = rd(page + 0x2C4), id = oid_of(page) ^ (s_rows.empty() ? 0x80000000u : s_rows.back().oid << 8);
    static unsigned long long empty; if (!s_rows.empty()) empty = 0; else { if (!empty) empty = GetTickCount64(); if (GetTickCount64() - empty < 1500) return; }   /* a page is not finished in its first moment */
    for (int i = 0; i < s_told_n; i++) if (s_told[i] == id) return;
    if (s_told_n >= 24) return; s_told[s_told_n++] = id;
    std::fprintf(stderr, "[uimouse] page %05X: %s, %u rows, %zu texts, pointer %.0f %.0f\n", oid_of(page), how, rd(page + 0x2C8), s_texts.size(), g_uim_x, g_uim_y);
    for (const Row& r : s_rows) std::fprintf(stderr, "[uimouse]   row %05X at %.0f %.0f, %.0f x %.0f\n", r.oid, r.x, r.y, r.w, r.h);
    if (s_rows.empty()) {
        if (ok(I)) for (uint32_t i = 0; i < rd(page + 0x2C8) && i < 24; i++) std::fprintf(stderr, "[uimouse]   item %05X\n", oid_of(rd(I + i * 4)));
        const uint32_t g = rec(page) ? rd(rec(page) + 0x20) : 0; int n = 0;
        for (size_t i = 0; i < s_texts.size() && n < 40; i++) if (s_texts[i].group == g) { const Text& t = s_texts[i]; n++; std::fprintf(stderr, "[uimouse]   text %05X in %05X at %.0f %.0f, %.0f x %.0f\n", t.oid, oid_of(t.parent), t.x, t.y, t.w, t.h); }
    }
    const uint32_t a = rd(page + 0x2D4), n = rd(page + 0x2D8);
    if (ok(a)) for (uint32_t i = 0; s_rows.empty() && i < n && i < 48; i++) std::fprintf(stderr, "[uimouse]   button %u %04X %05X -> %05X\n", rd(a + i * 16), rd(a + i * 16 + 4), rd(a + i * 16 + 8), rd(a + i * 16 + 12));
}
bool sideways(uint32_t page, uint32_t oid)   /* left and right do something in this row */
{
    const uint32_t a = rd(page + 0x2D4), n = rd(page + 0x2D8); if (!ok(a) || n > 4000) return false;
    for (uint32_t i = 0; i < n; i++) if (rd(a + i * 16) != 0 && (rd(a + i * 16 + 4) & 8) && rd(a + i * 16 + 8) == oid) return true;
    return false;
}
void look(ppu_context* c, uint32_t page)
{
    static unsigned long long at; const unsigned long long now = GetTickCount64();
    if (page != s_page || now - at > 60) { at = now; s_page = page; texts(c); tell(page, rows(page)); }
    if (s_rows.empty()) { if (now - g_uim_ms > 300) { g_uim_hit = -1; g_uim_side = 0; } return; }   /* unless another page was just found under the pointer */
    /* every row reaches half way to the next one, above and below the same */
    const float x = g_uim_x, y = g_uim_y; const Row* hit = nullptr; float best = 1e9f;
    for (const Row& r : s_rows) {
        float up = r.h * 0.65f, dn = up, lf = r.w * 0.5f + 60.f, rt = lf; bool u = false, d = false;
        for (const Row& o : s_rows) { const float dy = o.y - r.y, dx = o.x - r.x;
            if (dy > 8.f && dy < 110.f) { up = u ? std::fmin(up, dy * 0.5f) : dy * 0.5f; u = true; } else if (dy < -8.f && dy > -110.f) { dn = d ? std::fmin(dn, -dy * 0.5f) : -dy * 0.5f; d = true; }
            if (std::fabs(dy) <= 8.f && dx > 8.f) rt = std::fmin(rt, dx * 0.5f); else if (std::fabs(dy) <= 8.f && dx < -8.f) lf = std::fmin(lf, -dx * 0.5f); }
        if (!u && d) up = dn; if (!d && u) dn = up;
        if (y > r.y + up || y < r.y - dn || x < r.x - lf || x > r.x + rt) continue;
        const float q = std::fabs(y - r.y) + std::fabs(x - r.x) * (rt < r.w * 0.5f + 60.f || lf < r.w * 0.5f + 60.f ? 1.f : 0.f); if (q < best) { best = q; hit = &r; }
    }
    const uint32_t f = rd(page + 0x2E4); static uint32_t want, want_on;
    if (hit && g_uim_moves != s_seen) {
        want = hit->oid != f ? hit->oid : 0; want_on = page;
        static int n; if (want && n++ < 40) std::fprintf(stderr, "[uimouse] pointer %.0f %.0f -> row %05X\n", x, y, want);
    }
    if (want && want_on == page) {   /* from the stage of one power to another power: over its own icon, as the game's buttons go */
        uint32_t to = want;
        if (oid_of(page) == P_PAGE && !in_strip(f) && in_strip(want) && in_strip(s_power) && s_power != want && leads(page, f, BACK) == s_power) to = s_power;
        save_menu::call(c, func_001769A8, page, to); if (to == want) want = 0;
    }
    s_seen = g_uim_moves; g_uim_side = hit && sideways(page, hit->oid); g_uim_hit = hit ? 1 : 0; g_uim_ms = now;
}
void page_buttons(ppu_context* c)
{
    const uint64_t r3 = c->gpr[3];
    if (g_uim_on && ok((uint32_t)r3)) look(c, (uint32_t)r3 - 0x2BC);
    c->gpr[3] = r3; func_00498BC8(c);
}
void start()
{
    const char* e = std::getenv("UI_MOUSE"); if (e && *e == '0') return;
    ppu_register_function(PGM(0x00498BC8), page_buttons);
}
}
