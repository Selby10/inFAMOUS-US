/* RT_CITY=1: diagnostics only, for loading the whole city into ray tracing. Nothing in the picture changes.
 *
 * The city's placement models sit in guest memory: a header {draws, ndraws, matrices, nmatrices, 0, 0, records,
 * nrecords} (matrices end where the records start), 10-byte draws {u16 flags, matrix, record, ...}, 3x4 matrices and
 * 0x60-byte mesh records. In the game's files many records carry no vertex or index pointers. This looks at what is in
 * memory while the game runs:
 *   1. which loaded pieces have pointers to their shape, and whether pieces without one get one later;
 *   2. whether the game draws a shapeless piece anyway (same triangle count, vertex count and bounding box);
 *   3. for such a draw, which memory holds the address of its index list.
 * A background thread scans every few seconds. It only reads guest memory (ReadProcessMemory, so a page that goes away
 * cannot crash it). RT_CITY_DUMP=<file> also writes each new model (records, matrices, draws) to a file. */
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <unordered_set>
#include <algorithm>
#include <array>
#include <deque>
#include "rsx_commands.h"
#include "rsx_rt_city.h"
#include "rsx_rt_city_tiles.h"

extern "C" uint8_t* vm_base;
extern "C" uint32_t cellGcmResolveLocated(int local, uint32_t offset);

namespace {

struct Piece { uint32_t id, rec_ea, tris, nv; float box[6]; };
typedef unsigned long long u64k;

SRWLOCK s_lock = SRWLOCK_INIT;   /* guards s_wanted, s_matched, s_search */
std::multimap<uint32_t, Piece>* s_wanted;   /* shapeless pieces by triangle count */
std::set<u64k>* s_matched;                  /* pieces already seen drawn */
std::map<uint32_t, u64k>* s_search;         /* index-list address (EA or RSX offset) -> piece */
std::set<u64k>* s_ever_shape;               /* scan thread only from here */
std::set<u64k>* s_ever_none;
std::map<uint32_t, int>* s_rec_state;       /* record EA -> had a shape last time */
std::set<uint32_t>* s_dumped;
std::map<uint32_t, int>* s_refs;            /* searched value -> hits logged */
FILE* s_dump;
size_t s_dump_bytes;
volatile LONG s_nmatched;

inline uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
inline uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
inline float bef(const uint8_t* p) { uint32_t v = be32(p); float f; memcpy(&f, &v, 4); return f; }
inline float half(uint16_t h)
{
    const int e = (h >> 10) & 31, m = h & 1023;
    float v = e ? ldexpf((float)(m + 1024), e - 25) : ldexpf((float)m, -24);
    return (h & 0x8000) ? -v : v;
}
bool peek(uint32_t ea, void* dst, size_t n)
{
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), vm_base + ea, dst, n, &got) && got == n;
}
u64k piece_key(uint32_t id, const float box[6])
{
    u64k h = 1469598103934665603ull;
    const uint8_t* p = (const uint8_t*)box;
    for (int i = 0; i < 24; i++) h = (h ^ p[i]) * 1099511628211ull;
    return (h << 16) ^ id;
}
void log_words(const char* tag, uint32_t ea, const uint8_t* p, int words)
{
    char line[512]; int n = snprintf(line, sizeof line, "[RT-CITY] %s %08X:", tag, ea);
    for (int i = 0; i < words && n < 480; i++) n += snprintf(line + n, sizeof line - n, " %08X", be32(p + 4 * i));
    fprintf(stderr, "%s\n", line);
}

/* ---- the draw side ------------------------------------------------------------------------------------------- */
struct Run { uint32_t ea, off, count, next, isz, vea, stride, type; int live; };
Run s_run;

bool shape_fits(const Run& r, const Piece& p)
{
    if (r.type != 2 && r.type != 3) return false;   /* float / half positions only */
    const float ext = fmaxf(fmaxf(p.box[3] - p.box[0], p.box[4] - p.box[1]), fmaxf(p.box[5] - p.box[2], 0.001f));
    const float tol = fmaxf(0.05f, 0.01f * ext);
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
    const uint8_t* v = vm_base + r.vea;
    for (uint32_t i = 0; i < p.nv; i++, v += r.stride) {
        for (int k = 0; k < 3; k++) {
            const float x = r.type == 2 ? bef(v + 4 * k) : half(be16(v + 2 * k));
            if (!(x >= p.box[k] - tol && x <= p.box[k + 3] + tol)) return false;
            if (x < lo[k]) lo[k] = x;
            if (x > hi[k]) hi[k] = x;
        }
    }
    for (int k = 0; k < 3; k++)
        if (lo[k] - p.box[k] > 0.1f * ext || p.box[k + 3] - hi[k] > 0.1f * ext) return false;
    return true;
}

void check_run(const Run& r)
{
    if (r.count < 24 || r.count % 3 || r.count > 196608 || !r.stride) return;
    const uint32_t tris = r.count / 3;
    AcquireSRWLockExclusive(&s_lock);
    auto range = s_wanted->equal_range(tris);
    int32_t mx = -1;
    for (auto it = range.first; it != range.second; ++it) {
        const Piece& p = it->second;
        const u64k key = piece_key(p.id, p.box);
        if (s_matched->count(key)) continue;
        if (mx < 0) {
            const uint8_t* ip = vm_base + r.ea;
            for (uint32_t i = 0; i < r.count; i++) {
                const int32_t x = r.isz == 2 ? be16(ip + 2 * i) : (int32_t)be32(ip + 4 * i);
                if (x > mx) mx = x;
            }
        }
        if ((uint32_t)(mx + 1) != p.nv || !shape_fits(r, p)) continue;
        s_matched->insert(key);
        const LONG n = InterlockedIncrement(&s_nmatched);
        (*s_search)[r.ea] = key;
        (*s_search)[r.off] = key;
        if (n <= 200)
            fprintf(stderr, "[RT-CITY] DRAWN shapeless piece id=%04X tris=%u verts=%u rec=%08X idx=%08X (rsx %08X, %u-byte) "
                            "vtx=%08X stride=%u type=%u box=(%.1f %.1f %.1f)-(%.1f %.1f %.1f)\n",
                    p.id, p.tris, p.nv, p.rec_ea, r.ea, r.off, r.isz, r.vea, r.stride, r.type,
                    p.box[0], p.box[1], p.box[2], p.box[3], p.box[4], p.box[5]);
    }
    ReleaseSRWLockExclusive(&s_lock);
}

/* ---- the memory side ----------------------------------------------------------------------------------------- */
struct Totals { uint32_t models, pieces, shaped, none, filled, lost; uint64_t pl_shaped, pl_none; float lo[2], hi[2]; };

/* ---- shapes and placements for the ray tracer (RT_CITY_VIEW) ------------------------------------------------- */
int s_view, s_show;   /* the city is wanted for tracing; RT_CITY_VIEW */
std::deque<RtCityPiece>* s_pieces;                  /* guarded by s_lock; entries never change or move */
std::unordered_map<u64k, int>* s_piece_of;          /* content key -> piece, -1 = could not be read (scan thread) */
std::shared_ptr<const RtCitySnap>* s_snap;          /* guarded by s_lock */
struct Build { std::shared_ptr<RtCitySnap> snap; std::set<std::array<long, 13>> seen; uint32_t unreadable = 0, lod = 0, origin = 0, far_only = 0;
    struct Model { uint32_t at, dn, mn, rn; std::vector<uint8_t> recs, draws, mats, shaped; };
    std::vector<Model> models;
    std::set<std::pair<int, int>> loaded;   /* tiles whose real buildings are in memory */
    bool shown_far = false; };

/* the hexagonal tile (column, row) a world position lies in */
std::pair<int, int> tile_at(float x, float y)
{
    const int g0 = (int)lroundf(x / 10500.0f);
    std::pair<int, int> best(0, 0); float bd = 1e30f;
    for (int g = g0 - 1; g <= g0 + 1; g++) {
        const float half_row = (g & 1) ? 0.5f : 0.0f;
        const int r = (int)lroundf(y / 12124.3557f - half_row);
        const float dx = x - g * 10500.0f, dy = y - (r + half_row) * 12124.3557f, d = dx * dx + dy * dy;
        if (d < bd) { bd = d; best = std::make_pair(g, r); }
    }
    return best;
}

/* The record does not say how far apart the vertices are: take the spacing (float or half positions) whose vertices
 * fill the record's bounding box. */
bool decode_positions(uint32_t vea, uint32_t nv, const float box[6], std::vector<float>& out)
{
    static std::vector<uint8_t> buf;
    size_t have = 0;
    for (size_t s = 64; s >= 6 && !have; s = s > 16 ? s / 2 : s - 2) {
        buf.resize((size_t)nv * s);
        if (peek(vea, buf.data(), buf.size())) have = buf.size();
    }
    if (!have) return false;
    const float ext = fmaxf(fmaxf(box[3] - box[0], box[4] - box[1]), fmaxf(box[5] - box[2], 0.001f));
    const float tol = fmaxf(0.05f, 0.002f * ext);
    float best = 0.10f; uint32_t bst = 0; int btype = 0;
    static const uint8_t common[] = { 12, 16, 20, 24, 26 };
    for (int type = 2; type <= 3 && best >= 0.005f; type++) {
        const uint32_t sz = type == 2 ? 12 : 6;
        for (int n = 0; n < 5 + 30 && best >= 0.005f; n++) {
            const uint32_t st = n < 5 ? common[n] : 6 + 2 * (uint32_t)(n - 5);
            if (st < sz || (size_t)(nv - 1) * st + sz > have) continue;
            float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
            uint32_t i = 0;
            for (; i < nv; i++) {
                const uint8_t* v = buf.data() + (size_t)i * st;
                int k = 0;
                for (; k < 3; k++) {
                    const float x = type == 2 ? bef(v + 4 * k) : half(be16(v + 2 * k));
                    if (!(x >= box[k] - tol && x <= box[k + 3] + tol)) break;
                    if (x < lo[k]) lo[k] = x;
                    if (x > hi[k]) hi[k] = x;
                }
                if (k < 3) break;
            }
            if (i < nv) continue;
            float dev = 0;
            for (int k = 0; k < 3; k++) {
                if (box[k + 3] - box[k] < 10.05f)   /* the game widens boxes to at least 10: only the middle counts */
                    dev = fmaxf(dev, fabsf(lo[k] + hi[k] - box[k] - box[k + 3]) * 0.5f / ext);
                else dev = fmaxf(dev, fmaxf(fabsf(lo[k] - box[k]), fabsf(hi[k] - box[k + 3])) / ext);
            }
            if (dev < best - 1e-4f) { best = dev; bst = st; btype = type; }
        }
    }
    if (!bst) return false;
    out.resize((size_t)nv * 3);
    for (uint32_t i = 0; i < nv; i++) {
        const uint8_t* v = buf.data() + (size_t)i * bst;
        for (int k = 0; k < 3; k++) out[i * 3 + k] = btype == 2 ? bef(v + 4 * k) : half(be16(v + 2 * k));
    }
    return true;
}

/* one loaded record -> piece number, or -1 */
int city_piece(const uint8_t* r)
{
    const uint32_t tris = be16(r + 4), nv = be32(r + 0x54), ie = be32(r + 0x4C);
    float box[6];
    for (int k = 0; k < 6; k++) box[k] = bef(r + 0x10 + 4 * k);
    const u64k key = piece_key(be32(r), box) ^ ((u64k)nv << 40) ^ ((u64k)tris << 20);
    auto it = s_piece_of->find(key);
    if (it != s_piece_of->end()) return it->second;
    std::vector<uint8_t> ib((size_t)tris * 6);
    if (!peek(ie, ib.data(), ib.size())) return -1;   /* not there yet: try again next scan */
    std::vector<float> v;
    bool ok = true;
    for (uint32_t i = 0; ok && i < tris * 3; i++) ok = be16(&ib[2 * i]) < nv;
    if (ok) {
        const uint32_t s0 = be32(r + 0x34), s1 = be32(r + 0x3C);
        ok = (s0 && s0 != 0xFFFFFFFFu && decode_positions(s0, nv, box, v)) ||
             (s1 && s1 != 0xFFFFFFFFu && decode_positions(s1, nv, box, v));
    }
    if (!ok) {
        static int shown = 0;
        if (shown < 24) {   /* evidence for the records that cannot be read */
            shown++;
            char hx[2][100];
            for (int w = 0; w < 2; w++) {
                uint8_t b[48] = { 0 }; const uint32_t ea = be32(r + (w ? 0x3C : 0x34));
                if (!ea || ea == 0xFFFFFFFFu || !peek(ea, b, sizeof b)) { strcpy(hx[w], "-"); continue; }
                for (int k = 0; k < 48; k++) sprintf(hx[w] + 2 * k, "%02x", b[k]);
            }
            uint32_t mx = 0; for (uint32_t i = 0; i < tris * 3; i++) mx = be16(&ib[2 * i]) > mx ? be16(&ib[2 * i]) : mx;
            fprintf(stderr, "[RT-CITY] unreadable: flags %04x levels %08x tris %u verts %u max index %u box %.2f %.2f %.2f .. %.2f %.2f %.2f "
                            "stream0 %08x %s stream1 %08x %s\n",
                    be16(r + 6), be32(r + 0xC), tris, nv, mx, box[0], box[1], box[2], box[3], box[4], box[5],
                    be32(r + 0x34), hx[0], be32(r + 0x3C), hx[1]);
        }
        (*s_piece_of)[key] = -1; return -1;
    }
    float* vv = (float*)malloc(v.size() * sizeof(float));
    uint16_t* ix = (uint16_t*)malloc((size_t)tris * 6);
    if (!vv || !ix) { free(vv); free(ix); return -1; }
    memcpy(vv, v.data(), v.size() * sizeof(float));
    for (uint32_t i = 0; i < tris * 3; i++) ix[i] = be16(&ib[2 * i]);
    AcquireSRWLockExclusive(&s_lock);
    const int id = (int)s_pieces->size();
    s_pieces->push_back({ nv, tris * 3, vv, ix });
    ReleaseSRWLockExclusive(&s_lock);
    (*s_piece_of)[key] = id;
    return id;
}

void city_model(Build& b, const std::vector<uint8_t>& recs, const std::vector<uint8_t>& draws, const std::vector<uint8_t>& mats,
                const std::vector<uint8_t>& shaped, uint32_t dn, uint32_t mn, uint32_t rn, const float obj[12])
{
    static int lod_all = -1;
    if (lod_all < 0) { const char* e = getenv("RT_CITY_LOD"); lod_all = (e && *e == '1') ? 1 : 0; }
    std::vector<int> piece(rn, -2);
    for (uint32_t i = 0; i < dn; i++) {
        const uint8_t* d = draws.data() + (size_t)i * 10;
        const uint32_t m = be16(d + 2), rr = be16(d + 4), r = rr & 0x1FFF;
        if (m >= mn || r >= rn || !shaped[r]) continue;
        if ((rr >> 13) && !lod_all) { b.lod++; continue; }   /* probably other detail levels; RT_CITY_LOD=1 keeps them */
        const uint8_t* rec = recs.data() + (size_t)r * 0x60;
        if (piece[r] == -2) {
            piece[r] = city_piece(rec);
            if (piece[r] < 0) b.unreadable++;
            else b.snap->by_idx[be32(rec + 0x4C)] = { (uint32_t)piece[r], be32(rec + 8) };
        }
        if (piece[r] < 0) continue;
        RtCityInst in; in.piece = (uint32_t)piece[r];
        /* +0x0C, +0x0D: the first and last detail level (0 = nearest) the game shows this part at */
        static int far_too = -1;
        if (far_too < 0) { const char* e = getenv("RT_CITY_FAR"); far_too = (e && *e == '1') ? 1 : 0; }
        in.far_only = rec[0x0C] > 0 && !far_too; in.mat = be32(rec + 8);
        const uint8_t* mp = mats.data() + (size_t)m * 48;
        float mm[12];
        for (int k = 0; k < 12; k++) mm[k] = bef(mp + 4 * k);
        for (int a = 0; a < 3; a++) for (int c = 0; c < 4; c++)
            in.m[a * 4 + c] = obj[a * 4] * mm[c] + obj[a * 4 + 1] * mm[4 + c] + obj[a * 4 + 2] * mm[8 + c] + (c == 3 ? obj[a * 4 + 3] : 0.0f);
        bool ok = true;
        for (int k = 0; k < 12; k++) ok = ok && in.m[k] > -1e6f && in.m[k] < 1e6f;
        if (!ok) continue;
        {
            float bc[3], bh[3], r2 = 0;
            for (int k = 0; k < 3; k++) { const float lo = bef(rec + 0x10 + 4 * k), hi = bef(rec + 0x1C + 4 * k); bc[k] = (lo + hi) * 0.5f; bh[k] = (hi - lo) * 0.5f; }
            for (int a = 0; a < 3; a++) {
                in.c[a] = in.m[a * 4] * bc[0] + in.m[a * 4 + 1] * bc[1] + in.m[a * 4 + 2] * bc[2] + in.m[a * 4 + 3];
                const float h = fabsf(in.m[a * 4]) * bh[0] + fabsf(in.m[a * 4 + 1]) * bh[1] + fabsf(in.m[a * 4 + 2]) * bh[2];
                r2 += h * h;
            }
            in.r = sqrtf(r2);
        }
        std::array<long, 13> sig = { (long)in.piece };
        for (int k = 0; k < 12; k++) sig[k + 1] = lroundf(in.m[k] * ((k & 3) == 3 ? 1.0f : 100.0f));
        if (rec[0x0C] > 0 && !far_too && b.shown_far) {
            /* a far-away stand-in: wanted where the real tile is not loaded */
            if (!b.loaded.count(tile_at(in.c[0], in.c[1]))) in.far_only = 0;
        }
        if (b.seen.insert(sig).second) {
            static std::map<std::array<long, 13>, uint32_t> uids;
            in.uid = uids.emplace(sig, (uint32_t)uids.size()).first->second;
            b.snap->inst.push_back(in); b.far_only += in.far_only; }
    }
}

/* Where is each model? A model header sits 0x90 into an object that serves as a template. Every live copy in the world -
 * a tile's buildings, the elevated tracks, a chair - is an object of its own that points at its template and carries its
 * finished world matrix 0x9C after that pointer (4x4, translation in the last row). So: find all pointers to templates
 * and keep those followed by such a matrix. Checked against 2,656 draws of one moment: 96% land where the game drew. */
struct Live { uint32_t at; float m[12]; int still; uint32_t scan; };
std::map<uint32_t, Live>* s_live;   /* by the address of the pointer */

struct LiveStats { uint32_t copies, moving, effects, vehicles; };

/* a car, a train or a part of one? Every live copy keeps its parent's address 8 bytes after its template pointer. */
bool vehicle_part(uint32_t q, uint32_t templ)
{
    uint8_t w[4];
    for (int up = 0; up < 6; up++) {
        if (!peek(templ, w, 4)) return false;
        const uint32_t cls = be32(w);
        if (cls == 0x17F || cls == 0x1A5) return true;
        if (!peek(q + 8, w, 4)) return false;
        const uint32_t parent = be32(w);
        if (!parent || (parent & 15) || !peek(parent + 0x14, w, 4)) return false;
        templ = be32(w); q = parent + 0x14;
        if (!templ || (templ & 15)) return false;
    }
    return false;
}
void find_live(const Build& b, std::map<uint32_t, std::vector<uint32_t>>& out, LiveStats& st)
{
    static uint8_t bloom[8192]; static std::vector<uint8_t> buf(1u << 20); static uint32_t scan_no = 0;
    std::unordered_map<uint32_t, uint32_t> want;   /* template address -> model */
    memset(bloom, 0, sizeof bloom); memset(&st, 0, sizeof st);
    scan_no++;
    for (uint32_t i = 0; i < b.models.size(); i++) {
        const uint32_t o = b.models[i].at - 0x90;
        uint8_t c[4];
        if ((o & 15) || !peek(o, c, 4)) continue;
        const uint32_t cls = be32(c);
        if (cls == 0x1CA || cls == 0x174) { st.effects++; continue; }   /* explosion debris (xps_*, blast_shard): kept ready, not shown */
        want[o] = i;
        const uint32_t h = (o >> 4) & 0xFFFF; bloom[h >> 3] |= (uint8_t)(1 << (h & 7));
    }
    uint64_t ea = 0x10000;
    while (ea < 0x100000000ull) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(vm_base + ea, &mbi, sizeof mbi)) break;
        const uint64_t end = (uint64_t)((uint8_t*)mbi.BaseAddress + mbi.RegionSize - vm_base);
        const bool ok = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && !(ea >= 0xC0000000u && ea < 0xD0000000u);
        for (uint64_t at = ea; ok && at < end; at += buf.size()) {
            const size_t n = (size_t)(end - at < buf.size() ? end - at : buf.size());
            if (!peek((uint32_t)at, buf.data(), n)) continue;
            for (size_t o = 0; o + 4 <= n; o += 4) {
                if (buf[o + 3] & 15) continue;
                const uint32_t v = be32(&buf[o]), h = (v >> 4) & 0xFFFF;
                if (!((bloom[h >> 3] >> (h & 7)) & 1)) continue;
                auto it = want.find(v);
                if (it == want.end()) continue;
                const uint32_t q = (uint32_t)(at + o);
                uint8_t w[64];
                if (!peek(q + 0x9C, w, sizeof w)) continue;
                float m[16]; bool good = true;
                for (int k = 0; k < 16; k++) { m[k] = bef(w + 4 * k); good = good && m[k] > -3e5f && m[k] < 3e5f; }
                good = good && m[3] == 0.0f && m[7] == 0.0f && m[11] == 0.0f && m[15] == 1.0f;
                for (int r = 0; good && r < 3; r++) {
                    const float l = m[r * 4] * m[r * 4] + m[r * 4 + 1] * m[r * 4 + 1] + m[r * 4 + 2] * m[r * 4 + 2];
                    good = l > 1e-4f && l < 1e4f;
                }
                if (!good) continue;
                if (vehicle_part(q, v)) {   /* parked or not, they ride on springs and drive off: captured as drawn */
                    st.vehicles++;
                    const Build::Model& mv = b.models[it->second];
                    for (uint32_t r = 0; r < mv.rn; r++) b.snap->moving.insert(be32(&mv.recs[(size_t)r * 0x60 + 0x4C]));
                    continue;
                }
                Live now; now.at = v + 0x90; now.scan = scan_no; now.still = 0;
                for (int r = 0; r < 3; r++) for (int c = 0; c < 4; c++) now.m[r * 4 + c] = m[c * 4 + r];
                auto was = s_live->find(q);
                if (was != s_live->end() && was->second.at == now.at) {   /* moving things are left to the game's own drawing */
                    float d = 0.0f;
                    for (int k = 0; k < 12; k++) d = fmaxf(d, fabsf(now.m[k] - was->second.m[k]) * ((k & 3) == 3 ? 1.0f : 50.0f));
                    now.still = d > 0.5f ? -3 : was->second.still < 0 ? was->second.still + 1 : 0;
                }
                (*s_live)[q] = now;
                if (now.still < 0) {
                    st.moving++;
                    const Build::Model& mv = b.models[it->second];
                    for (uint32_t r = 0; r < mv.rn; r++) b.snap->moving.insert(be32(&mv.recs[(size_t)r * 0x60 + 0x4C]));
                    continue;
                }
                out[it->second].push_back(q); st.copies++;
            }
        }
        if (end <= ea) break;
        ea = end;
    }
    for (auto it = s_live->begin(); it != s_live->end();) it = it->second.scan != scan_no ? s_live->erase(it) : std::next(it);
}

void place_models(Build& b)
{
    std::map<uint32_t, std::vector<uint32_t>> where; LiveStats st;
    find_live(b, where, st);
    std::set<std::string> names;
    for (const auto& kv : where) {   /* which tiles are really there? each is known by its largest model */
        const Build::Model& m = b.models[kv.first];
        for (const CityTile& t : kCityTiles)
            if (m.rn == t.rn && m.mn == t.mn && m.dn == t.dn) {
                const float* x = (*s_live)[kv.second[0]].m;
                const float cx = t.off_centre ? t.gx * 10500.0f : x[3], cy = t.off_centre ? (t.gy + t.gx * 0.5f) * 12124.3557f : x[7];
                b.loaded.insert(tile_at(cx, cy)); names.insert(t.name);
            }
    }
    b.shown_far = !b.loaded.empty();
    for (const auto& kv : where) {
        const Build::Model& m = b.models[kv.first];
        for (uint32_t q : kv.second) city_model(b, m.recs, m.draws, m.mats, m.shaped, m.dn, m.mn, m.rn, (*s_live)[q].m);
    }
    b.origin = (uint32_t)(b.models.size() - where.size());
    static std::string last; static uint32_t lines = 0; std::string now;
    for (const std::string& n : names) now += " " + n;
    if (now != last || lines++ % 10 == 0) {
        last = now;
        fprintf(stderr, "[RT-CITY] live copies: %u of %zu models, %u moving and %u vehicle parts left out, %u debris templates left out | tiles loaded: %zu:%s\n",
                st.copies, where.size(), st.moving, st.vehicles, st.effects, names.size(), now.c_str());
    }
    b.models.clear();
}

/* ---- RT_CITY_SNAP ---- */
int s_snap_on; char s_snap_path[600]; volatile LONG s_snap_state;   /* 0 waiting, 1 draws taken, 2 done */
std::vector<RtCityDraw>* s_snap_draws; float s_snap_cam[3];
void write_snap(void)
{
    FILE* f = fopen(s_snap_path, "wb");
    if (!f) { fprintf(stderr, "[RT-CITY] cannot write %s\n", s_snap_path); return; }
    const uint32_t n = (uint32_t)s_snap_draws->size();
    uint64_t total = 0;
    fwrite("CSNP", 1, 4, f); fwrite(&n, 4, 1, f); fwrite(s_snap_cam, 4, 3, f);
    fwrite(s_snap_draws->data(), sizeof(RtCityDraw), n, f);
    static uint8_t page[65536]; static const uint8_t zero[65536] = { 0 };
    uint64_t ea = 0x10000;
    while (ea < 0x100000000ull && total < (900ull << 20)) {   /* 64 KB pages that hold anything: address, bytes */
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(vm_base + ea, &mbi, sizeof mbi)) break;
        const uint64_t end = (uint64_t)((uint8_t*)mbi.BaseAddress + mbi.RegionSize - vm_base);
        const bool ok = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && !(ea >= 0xC0000000u && ea < 0xD0000000u);
        for (uint64_t at = ea; ok && at < end; at += sizeof page) {
            const uint32_t k = (uint32_t)(end - at < sizeof page ? end - at : sizeof page), a = (uint32_t)at;
            if (!peek(a, page, k) || !memcmp(page, zero, k)) continue;
            fwrite(&a, 4, 1, f); fwrite(&k, 4, 1, f); fwrite(page, 1, k, f); total += k;
        }
        if (end <= ea) break;
        ea = end;
    }
    fclose(f);
    fprintf(stderr, "[RT-CITY] memory snapshot written: %s, %u draws, %llu MB\n", s_snap_path, n, (unsigned long long)(total >> 20));
}

void publish(Build& b)
{
    place_models(b);
    RtCitySnap& s = *b.snap;
    std::sort(s.inst.begin(), s.inst.end(), [](const RtCityInst& a, const RtCityInst& c) { return a.piece < c.piece; });
    for (uint32_t i = 0; i < s.inst.size(); i++) if (!i || s.inst[i].piece != s.inst[i - 1].piece) s.first[s.inst[i].piece] = i;
    static uint32_t serial = 0, lines = 0;
    s.serial = ++serial;
    if (lines++ % 10 == 0)
        fprintf(stderr, "[RT-CITY] for ray tracing: %zu placements of %zu pieces (%zu shapes read so far, %u records unreadable, "
                        "%u placements of other detail levels left out, %u models without a live copy, %u far-away stand-ins not traced)\n",
                s.inst.size(), s.first.size(), s_pieces->size(), b.unreadable, b.lod, b.origin, b.far_only);
    AcquireSRWLockExclusive(&s_lock);
    *s_snap = b.snap;
    ReleaseSRWLockExclusive(&s_lock);
}

void one_model(uint32_t at, const uint8_t* h, Totals& t, std::multimap<uint32_t, Piece>& wanted, Build* build)
{
    const uint32_t dl = be32(h), dn = be32(h + 4), ml = be32(h + 8), mn = be32(h + 12), rl = be32(h + 24), rn = be32(h + 28);
    static std::vector<uint8_t> recs, draws, mats;
    recs.resize((size_t)rn * 0x60); draws.resize((size_t)dn * 10); mats.resize((size_t)mn * 48);
    if (!peek(rl, recs.data(), recs.size()) || !peek(dl, draws.data(), draws.size()) || !peek(ml, mats.data(), mats.size()))
        return;
    std::vector<uint8_t> shaped(rn, 0), sane(rn, 0);
    uint32_t nsane = 0;
    for (uint32_t i = 0; i < rn; i++) {
        const uint8_t* r = recs.data() + (size_t)i * 0x60;
        const uint32_t tris = be16(r + 4), nv = be32(r + 0x54);
        bool ok = tris && nv >= 3 && nv < 65536;
        for (int k = 0; ok && k < 3; k++) {
            const float a = bef(r + 0x10 + 4 * k), b = bef(r + 0x1C + 4 * k);
            ok = a <= b && a > -1e6f && b < 1e6f;
        }
        sane[i] = ok; nsane += ok;
    }
    if (nsane * 10 < rn * 9) return;   /* not a model after all */
    t.models++;
    for (uint32_t i = 0; i < rn; i++) {
        if (!sane[i]) continue;
        const uint8_t* r = recs.data() + (size_t)i * 0x60;
        const uint32_t ea = rl + i * 0x60;
        auto set = [&](int o) { const uint32_t v = be32(r + o); return v != 0 && v != 0xFFFFFFFFu; };
        const bool has = (set(0x4C) || set(0x50)) && (set(0x34) || set(0x38) || set(0x3C) || set(0x40));
        shaped[i] = has;
        Piece p = { be32(r), ea, be16(r + 4), be32(r + 0x54), {0} };
        for (int k = 0; k < 6; k++) p.box[k] = bef(r + 0x10 + 4 * k);
        const u64k key = piece_key(p.id, p.box);
        t.pieces++;
        auto was = s_rec_state->find(ea);
        if (was != s_rec_state->end() && was->second != (int)has) { if (has) t.filled++; else t.lost++; }
        (*s_rec_state)[ea] = has;
        if (has) {
            t.shaped++; s_ever_shape->insert(key);
        } else {
            t.none++; wanted.insert({ p.tris, p });
            if (s_ever_none->insert(key).second && s_ever_none->size() <= 12) log_words("no-shape record", ea, r, 24);
        }
    }
    for (uint32_t i = 0; i < dn; i++) {
        const uint8_t* d = draws.data() + (size_t)i * 10;
        const uint32_t m = be16(d + 2), r = be16(d + 4) & 0x1FFF;
        if (m >= mn || r >= rn || !sane[r]) continue;
        if (shaped[r]) t.pl_shaped++; else t.pl_none++;
        const float x = bef(mats.data() + (size_t)m * 48 + 12), y = bef(mats.data() + (size_t)m * 48 + 28);
        if (x > -1e6f && x < 1e6f && y > -1e6f && y < 1e6f) {
            if (x < t.lo[0]) t.lo[0] = x;
            if (x > t.hi[0]) t.hi[0] = x;
            if (y < t.lo[1]) t.lo[1] = y;
            if (y > t.hi[1]) t.hi[1] = y;
        }
    }
    if (build) build->models.push_back({ at, dn, mn, rn, recs, draws, mats, shaped });
    const uint32_t dkey = rl ^ (rn << 20) ^ (dn * 2654435761u);
    if (s_dump && s_dump_bytes < (200u << 20) && s_dumped->insert(dkey).second) {
        const uint32_t head[4] = { 0x4C444F4Du /* "MODL" */, at, rn, mn };
        fwrite(head, 4, 4, s_dump);
        fwrite(h, 1, 32, s_dump);
        fwrite(recs.data(), 1, recs.size(), s_dump);
        fwrite(mats.data(), 1, mats.size(), s_dump);
        fwrite(draws.data(), 1, draws.size(), s_dump);
        fflush(s_dump);
        s_dump_bytes += 48 + recs.size() + mats.size() + draws.size();
    }
}

void scan(Totals& t)
{
    static std::vector<uint8_t> buf((1u << 20) + 64);
    std::multimap<uint32_t, Piece> wanted;
    Build build; if (s_view) build.snap = std::make_shared<RtCitySnap>();
    std::map<uint32_t, u64k> search;
    AcquireSRWLockShared(&s_lock); search = *s_search; ReleaseSRWLockShared(&s_lock);
    static uint8_t bloom[8192]; memset(bloom, 0, sizeof bloom);
    for (auto& kv : search) { const uint32_t b = (kv.first >> 1) & 0xFFFF; bloom[b >> 3] |= (uint8_t)(1 << (b & 7)); }

    uint64_t ea = 0x10000;
    while (ea < 0x100000000ull) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(vm_base + ea, &mbi, sizeof mbi)) break;
        const uint64_t end = (uint64_t)((uint8_t*)mbi.BaseAddress + mbi.RegionSize - vm_base);
        const bool readable = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
        const bool vram = ea >= 0xC0000000u && ea < 0xD0000000u;   /* vertex data and textures, no models */
        for (uint64_t at = ea; readable && !vram && at < end; at += 1u << 20) {
            uint64_t n = end - at;
            if (n > (1u << 20) + 32) n = (1u << 20) + 32;   /* 32 = a header straddling two chunks */
            if (!peek((uint32_t)at, buf.data(), (size_t)n)) continue;
            const uint64_t lim = n < (1u << 20) ? n : (1u << 20);
            for (uint64_t o = 0; o < lim; o += 4) {
                const uint8_t* p = buf.data() + o;
                if (!search.empty()) {
                    const uint32_t v = be32(p), b = (v >> 1) & 0xFFFF;
                    if ((bloom[b >> 3] >> (b & 7)) & 1) {
                        auto it = search.find(v);
                        if (it != search.end() && (*s_refs)[v] < 4 && s_refs->size() <= 60) {
                            const uint32_t where = (uint32_t)(at + o), from = where - 0x50;
                            uint8_t around[96];
                            (*s_refs)[v]++;
                            if (peek(from, around, sizeof around)) {
                                fprintf(stderr, "[RT-CITY] address %08X (index list of piece id=%04X) is stored at %08X\n",
                                        v, (unsigned)(it->second & 0xFFFF), where);
                                log_words("  around", from, around, 24);
                            }
                        }
                    }
                }
                if (o + 32 > n) continue;
                if (be32(p + 16) || be32(p + 20)) continue;
                const uint32_t dl = be32(p), dn = be32(p + 4), ml = be32(p + 8), mn = be32(p + 12),
                               rl = be32(p + 24), rn = be32(p + 28);
                if (!mn || !rn || !dn || mn >= 100000 || rn >= 8192 || dn >= 200000 || !dl || (dl & 1)) continue;
                if ((uint64_t)ml + 48ull * mn != rl || (uint64_t)dl + 10ull * dn > ml) continue;
                one_model((uint32_t)(at + o), p, t, wanted, s_view ? &build : NULL);
            }
        }
        if (end <= ea) break;
        ea = end;
    }
    AcquireSRWLockExclusive(&s_lock); s_wanted->swap(wanted); ReleaseSRWLockExclusive(&s_lock);
    if (s_view) publish(build);
}

DWORD WINAPI scan_thread(void*)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    uint32_t n = 0, last = 0;
    for (;;) {
        for (int w = 0; w < (s_view ? 15 : 50); w++) {
            if (InterlockedCompareExchange(&s_snap_state, 2, 1) == 1) write_snap();
            Sleep(100);
        }
        if (!vm_base) continue;
        Totals t = {};
        t.lo[0] = t.lo[1] = 1e9f; t.hi[0] = t.hi[1] = -1e9f;
        const DWORD t0 = GetTickCount();
        scan(t);
        size_t never = 0;
        for (u64k k : *s_ever_none) never += !s_ever_shape->count(k);
        const uint32_t sig = t.models * 31 + t.pieces * 7 + t.shaped + (uint32_t)s_ever_none->size() + (uint32_t)s_nmatched;
        if (++n % 6 == 0 || sig != last)
            fprintf(stderr, "[RT-CITY] scan %u (%lu ms): models=%u pieces=%u with_shape=%u no_shape=%u filled_since=%u "
                            "emptied=%u | placements with_shape=%llu no_shape=%llu | x %.0f..%.0f y %.0f..%.0f | whole run: "
                            "pieces_with_shape=%zu never_shape=%zu shapeless_seen_drawn=%ld\n",
                    n, (unsigned long)(GetTickCount() - t0), t.models, t.pieces, t.shaped, t.none, t.filled, t.lost,
                    (unsigned long long)t.pl_shaped, (unsigned long long)t.pl_none,
                    t.models ? t.lo[0] : 0, t.models ? t.hi[0] : 0, t.models ? t.lo[1] : 0, t.models ? t.hi[1] : 0,
                    s_ever_shape->size(), never, (long)s_nmatched);
        last = sig;
    }
}

int start(void)
{
    int v;
    {
        const char* e = getenv("RT_CITY");
        const char* ev = getenv("RT_CITY_VIEW");
        s_show = ev && *ev == '1';
        s_view = s_show || (e && *e == '2');
        const char* es = getenv("RT_CITY_SNAP");
        s_snap_on = es && *es; if (s_snap_on) snprintf(s_snap_path, sizeof s_snap_path, "%s", es); s_snap_draws = new std::vector<RtCityDraw>;
        v = (e && (*e == '1' || *e == '2')) || s_view;
        if (v) {
            s_wanted = new std::multimap<uint32_t, Piece>; s_matched = new std::set<u64k>;
            s_search = new std::map<uint32_t, u64k>; s_ever_shape = new std::set<u64k>; s_ever_none = new std::set<u64k>;
            s_rec_state = new std::map<uint32_t, int>; s_dumped = new std::set<uint32_t>; s_refs = new std::map<uint32_t, int>;
            s_pieces = new std::deque<RtCityPiece>; s_piece_of = new std::unordered_map<u64k, int>;
            s_snap = new std::shared_ptr<const RtCitySnap>; s_live = new std::map<uint32_t, Live>;
            const char* d = getenv("RT_CITY_DUMP");
            if (d && *d) s_dump = fopen(d, "wb");
            fprintf(stderr, "[RT-CITY] on: scanning guest memory for city models every 5 s (dump: %s)\n",
                    s_dump ? d : "off");
            CloseHandle(CreateThread(NULL, 0, scan_thread, NULL, 0, NULL));
        }
    }
    return v;
}
int enabled(void)
{
    static const int v = start();   /* first called from either the FIFO or the render thread: run once */
    return v;
}

}   /* namespace */

/* Every indexed draw (render thread). Consecutive pieces of one index list are joined before checking. */
extern "C" void rsx_rt_city_note_draw(const rsx_state* st, uint32_t primitive, uint32_t first, uint32_t count)
{
    if (!enabled() || !vm_base || !st) return;
    const uint32_t isz = (((st->index_array_dma >> 4) & 0xF) == 1) ? 2u : 4u;
    const uint32_t off = st->index_array_offset + first * isz;
    const uint32_t ea = cellGcmResolveLocated((st->index_array_dma & 0xF) == 0, st->index_array_offset) + first * isz;
    const uint32_t a = st->vertex_attribs[0].offset;
    const uint32_t vea = cellGcmResolveLocated(!(a & 0x80000000u), a & 0x7FFFFFFFu);
    const bool tri = primitive == RSX_PRIMITIVE_TRIANGLES && st->vertex_attribs[0].enabled;
    if (s_run.live && tri && ea == s_run.next && vea == s_run.vea) {
        s_run.count += count; s_run.next += count * isz;
        return;
    }
    if (s_run.live) check_run(s_run);
    s_run = { ea, off, count, ea + count * isz, isz, vea, st->vertex_attribs[0].stride, st->vertex_attribs[0].type, tri };
}

int rsx_rt_city_active(void) { return enabled() && s_view; }
int rsx_rt_city_view(void) { return enabled() && s_show; }
std::shared_ptr<const RtCitySnap> rsx_rt_city_snapshot(void)
{
    if (!rsx_rt_city_active()) return nullptr;
    AcquireSRWLockShared(&s_lock);
    std::shared_ptr<const RtCitySnap> r = *s_snap;
    ReleaseSRWLockShared(&s_lock);
    return r;
}
RtCityPiece rsx_rt_city_piece(uint32_t i)
{
    AcquireSRWLockShared(&s_lock);
    const RtCityPiece p = (*s_pieces)[i];
    ReleaseSRWLockShared(&s_lock);
    return p;
}
int rsx_rt_city_snap_wanted(void) { return s_snap_on && s_snap_state == 0; }
void rsx_rt_city_snap(const float cam[3], const std::vector<RtCityDraw>& draws)
{
    if (!rsx_rt_city_snap_wanted()) return;
    *s_snap_draws = draws; memcpy(s_snap_cam, cam, sizeof s_snap_cam);
    InterlockedExchange(&s_snap_state, 1);   /* the scan thread writes the file */
}
