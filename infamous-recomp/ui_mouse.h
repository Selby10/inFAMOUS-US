/* Included by stubs.cpp, after save_menu.h: a mouse pointer for the game's own menu pages.
 *
 * A page (the pause menu, Saved Data, ...) hands its buttons to one virtual function every frame. Before it does, the pointer is laid
 * over the page's rows here: the row under a pointer that moved gets the highlight, in the way the game gives it. cellPad.c turns
 * the click into Cross (or into Right, for a row that has nothing but left and right) and the right button into Circle.
 *   page: +2C4 rows {objects, number}, +2D4 what its buttons do {kind 0 = go to, buttons, from, to}, +2E4 the highlighted row.
 *   A row has no place of its own. Its text has: a place on the page's picture (+60 in the parent's list of matrices, +F8) and its
 *   middle and lower edge from there (+90). The page is drawn in units of a 1280x720 picture with 0,0 in the middle and y upwards.
 * Which text belongs to which row: known for the pause menu and the saves. For other pages it is the column of texts that has as many
 * lines as the page has rows. A page where neither fits keeps the steps of before (cellPad.c). UI_MOUSE=0 disables. Log: "[uimouse]". */
extern "C" { extern volatile float g_uim_x, g_uim_y; extern volatile int g_uim_on, g_uim_hit, g_uim_side; extern volatile long g_uim_moves; extern volatile unsigned long long g_uim_ms; }
void func_00498BC8(ppu_context*);
namespace ui_mouse {
struct Text { uint32_t oid, parent; float x, y, h, w; };   /* middle, lower edge */
struct Row { uint32_t oid; float x, y, h, w; };
/* the pause menu of the US disc */
const uint32_t PAUSE_ROW[7] = { 0x19EA9, 0x19EAE, 0x19EAF, 0x19EB0, 0x19EB1, 0x19EB2, 0x1B59F }, PAUSE_A[7] = { 0x19E9E, 0x19EA7, 0x19EA5, 0x19EA3, 0x19EA2, 0x19E9F, 0x1B59D },
               PAUSE_B[7] = { 0x19E9D, 0x19EA8, 0x19EA6, 0x19EA4, 0x19EA1, 0x19EA0, 0x1B59E };
const uint32_t TEXT = 0x1D4, LISTS = 0x10000 - 24468;   /* the kind of a text; the world's lists of objects by kind */
int s_list = -1; std::vector<Text> s_texts; std::vector<Row> s_rows; uint32_t s_page, s_told[24]; int s_told_n; long s_seen; float s_x = 1e9f, s_y;

inline uint32_t rd(uint32_t a) { return vm_read32(a); }
inline float rf(uint32_t a) { const uint32_t u = vm_read32(a); float f; std::memcpy(&f, &u, 4); return f; }
inline bool ok(uint32_t p) { return p >= 0x10000u && p < 0xD0000000u && !(p & 3); }
inline uint32_t oid_of(uint32_t o) { const uint32_t r = ok(o) ? rd(o + 0x14) : 0; return ok(r) ? rd(r + 0xC) : 0xFFFFFFFFu; }
uint32_t world(ppu_context* c) { const uint32_t t = rd((uint32_t)c->gpr[2] - 0x7D74); return ok(t) ? rd(t - 0x7FF8) : 0; }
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
        if (vm_read8(o + 0x64) && ok(t.parent)) {
            const uint32_t J = rd(t.parent + 0xF8), k = rd(o + 0x60) + 1; if (!ok(J) || k > 1024) continue;
            for (uint32_t r = 0; r < 4; r++) for (uint32_t i = 0; i < 3; i++) m[r][i] = rf(J + k * 64 + r * 16 + i * 4);
        }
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
const char* rows(uint32_t page)
{
    s_rows.clear(); const uint32_t I = rd(page + 0x2C4), ni = rd(page + 0x2C8); if (!ok(I) || !ni || ni > 64) return "no rows";
    auto known = [&](const uint32_t* row, const uint32_t* a, const uint32_t* b, int n) {
        for (uint32_t i = 0; i < ni; i++) { const uint32_t o = oid_of(rd(I + i * 4)); for (int k = 0; k < n; k++) if (row[k] == o) for (const Text& t : s_texts) if (t.oid == a[k] || t.oid == b[k]) { s_rows.push_back({ o, t.x, t.y, t.h, t.w }); break; } }
        return s_rows.size() >= 1;
    };
    if (known(PAUSE_ROW, PAUSE_A, PAUSE_B, 7)) return "pause";
    if (known(save_menu::ROW_OID, save_menu::TXT_A, save_menu::TXT_B, save_menu::ROWS)) return "saves";
    const std::vector<uint32_t> o = order(page); if (o.size() < 2) return "not a list";
    for (size_t i = 0; i < s_texts.size(); i++) {   /* the column of each text */
        std::vector<Text> c; for (const Text& t : s_texts) if (t.parent == s_texts[i].parent && std::fabs(t.x - s_texts[i].x) < 3.f) { bool had = false; for (Text& u : c) had |= std::fabs(u.y - t.y) < 6.f; if (!had) c.push_back(t); }
        if (c.size() != o.size()) continue;
        std::sort(c.begin(), c.end(), [](const Text& a, const Text& b) { return a.y > b.y; });
        for (size_t k = 0; k < c.size(); k++) s_rows.push_back({ o[k], c[k].x, c[k].y, c[k].h, c[k].w });
        return "column";
    }
    return "not recognised";
}
void tell(uint32_t page, const char* how)   /* once for each page */
{
    const uint32_t I = rd(page + 0x2C4), id = oid_of(page); for (int i = 0; i < s_told_n; i++) if (s_told[i] == id) return;
    if (s_told_n >= 24) return; s_told[s_told_n++] = id;
    std::fprintf(stderr, "[uimouse] page %05X: %s, %u rows, %zu texts, pointer %.0f %.0f\n", id, how, rd(page + 0x2C8), s_texts.size(), g_uim_x, g_uim_y);
    for (const Row& r : s_rows) std::fprintf(stderr, "[uimouse]   row %05X at %.0f %.0f, %.0f x %.0f\n", r.oid, r.x, r.y, r.w, r.h);
    if (s_rows.empty()) {
        if (ok(I)) for (uint32_t i = 0; i < rd(page + 0x2C8) && i < 24; i++) std::fprintf(stderr, "[uimouse]   item %05X\n", oid_of(rd(I + i * 4)));
        for (size_t i = 0; i < s_texts.size() && i < 40; i++) { const Text& t = s_texts[i]; std::fprintf(stderr, "[uimouse]   text %05X in %05X at %.0f %.0f, %.0f x %.0f\n", t.oid, oid_of(t.parent), t.x, t.y, t.w, t.h); }
    }
    const uint32_t a = rd(page + 0x2D4), n = rd(page + 0x2D8);
    if (ok(a)) for (uint32_t i = 0; i < n && i < 48; i++) std::fprintf(stderr, "[uimouse]   button %u %04X %05X -> %05X\n", rd(a + i * 16), rd(a + i * 16 + 4), rd(a + i * 16 + 8), rd(a + i * 16 + 12));
}
bool sideways(uint32_t page, uint32_t oid)   /* left and right do something in this row */
{
    const uint32_t a = rd(page + 0x2D4), n = rd(page + 0x2D8); if (!ok(a) || n > 200) return false;
    for (uint32_t i = 0; i < n; i++) if ((rd(a + i * 16 + 4) & 8) && rd(a + i * 16 + 8) == oid) return true;
    return false;
}
void look(ppu_context* c, uint32_t page)
{
    static unsigned long long at; const unsigned long long now = GetTickCount64();
    if (page != s_page || now - at > 60) { at = now; s_page = page; texts(c); tell(page, rows(page)); }
    if (s_rows.empty()) { if (now - g_uim_ms > 300) { g_uim_hit = -1; g_uim_side = 0; } return; }   /* unless another page was just found under the pointer */
    float pitch = 1e9f; for (const Row& a : s_rows) for (const Row& b : s_rows) { const float d = std::fabs(a.y - b.y); if (&a != &b && d > 8.f && d < pitch) pitch = d; }
    const float x = g_uim_x, y = g_uim_y; const Row* hit = nullptr; float best = 1e9f;
    for (const Row& r : s_rows) {
        const float d = std::fabs(y - (r.y + r.h * 0.5f));
        if (d <= (pitch < 200.f ? pitch : r.h * 1.3f) * 0.5f + 1.f && x > r.x - r.w * 0.5f - 60.f && x < r.x + r.w + 30.f && d < best) { best = d; hit = &r; }
    }
    if (hit && g_uim_moves != s_seen && hit->oid != rd(page + 0x2E4)) {
        static int n; if (n++ < 12) std::fprintf(stderr, "[uimouse] pointer %.0f %.0f -> row %05X\n", x, y, hit->oid);
        save_menu::call(c, func_001769A8, page, hit->oid);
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
