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
#include <vector>
#include <map>
#include <set>
#include <unordered_set>
#include <algorithm>
#include <array>
#include <deque>
#include "rsx_commands.h"
#include "rsx_rt_city.h"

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
int s_view;
std::deque<RtCityPiece>* s_pieces;                  /* guarded by s_lock; entries never change or move */
std::unordered_map<u64k, int>* s_piece_of;          /* content key -> piece, -1 = could not be read (scan thread) */
std::shared_ptr<const RtCitySnap>* s_snap;          /* guarded by s_lock */
struct Build { std::shared_ptr<RtCitySnap> snap; std::set<std::array<long, 14>> seen; uint32_t unreadable = 0, lod = 0, origin = 0; };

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
            for (int k = 0; k < 3; k++) dev = fmaxf(dev, fmaxf(fabsf(lo[k] - box[k]), fabsf(hi[k] - box[k + 3])) / ext);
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
    if (!ok) { (*s_piece_of)[key] = -1; return -1; }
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
                const std::vector<uint8_t>& shaped, uint32_t dn, uint32_t mn, uint32_t rn)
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
            else b.snap->by_idx[be32(rec + 0x4C)] = (uint32_t)piece[r];
        }
        if (piece[r] < 0) continue;
        RtCityInst in; in.piece = (uint32_t)piece[r];
        const uint8_t* mp = mats.data() + (size_t)m * 48;
        for (int k = 0; k < 12; k++) in.m[k] = bef(mp + 4 * k);
        bool ok = true;
        for (int k = 0; k < 12; k++) ok = ok && in.m[k] > -1e6f && in.m[k] < 1e6f;
        if (!ok) continue;
        /* templates of things the game places itself sit unmoved around the world's origin: leave those out */
        if (fabsf(in.m[3]) + fabsf(in.m[7]) + fabsf(in.m[11]) < 1e-3f && fabsf(in.m[0] - 1) + fabsf(in.m[5] - 1) + fabsf(in.m[10] - 1) < 1e-3f) {
            const float cx = bef(rec + 0x10) + bef(rec + 0x1C), cy = bef(rec + 0x14) + bef(rec + 0x20);
            if (fabsf(cx) < 1000.0f && fabsf(cy) < 1000.0f) { b.origin++; continue; }
        }
        std::array<long, 14> sig = { (long)in.piece };
        for (int k = 0; k < 12; k++) sig[k + 1] = lroundf(in.m[k] * ((k & 3) == 3 ? 1.0f : 100.0f));
        if (b.seen.insert(sig).second) b.snap->inst.push_back(in);
    }
}

void publish(Build& b)
{
    RtCitySnap& s = *b.snap;
    std::sort(s.inst.begin(), s.inst.end(), [](const RtCityInst& a, const RtCityInst& c) { return a.piece < c.piece; });
    for (uint32_t i = 0; i < s.inst.size(); i++) if (!i || s.inst[i].piece != s.inst[i - 1].piece) s.first[s.inst[i].piece] = i;
    static uint32_t serial = 0, lines = 0;
    s.serial = ++serial;
    if (lines++ % 4 == 0)
        fprintf(stderr, "[RT-CITY] for ray tracing: %zu placements of %zu pieces (%zu shapes read so far, %u records unreadable, "
                        "%u placements of other detail levels left out, %u at the origin left out)\n",
                s.inst.size(), s.first.size(), s_pieces->size(), b.unreadable, b.lod, b.origin);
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
    if (build) city_model(*build, recs, draws, mats, shaped, dn, mn, rn);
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
        Sleep(n || !s_view ? 5000 : 1000);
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
        s_view = ev && *ev == '1';
        v = (e && *e == '1') || s_view;
        if (v) {
            s_wanted = new std::multimap<uint32_t, Piece>; s_matched = new std::set<u64k>;
            s_search = new std::map<uint32_t, u64k>; s_ever_shape = new std::set<u64k>; s_ever_none = new std::set<u64k>;
            s_rec_state = new std::map<uint32_t, int>; s_dumped = new std::set<uint32_t>; s_refs = new std::map<uint32_t, int>;
            s_pieces = new std::deque<RtCityPiece>; s_piece_of = new std::unordered_map<u64k, int>;
            s_snap = new std::shared_ptr<const RtCitySnap>;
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

int rsx_rt_city_view(void) { return enabled() && s_view; }
std::shared_ptr<const RtCitySnap> rsx_rt_city_snapshot(void)
{
    if (!rsx_rt_city_view()) return nullptr;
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
