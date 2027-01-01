/* HD PICTURES (included by rsx_d3d12_backend.c after rsx_picmods.h): larger versions of the game's pictures.
 *
 * mods\<Mod>\textures.hdp holds them (tools/make_hdpack.py); the mod is one row of the settings menu's Mods tab. A picture is
 * found by the game's own bytes: checksum, size, format and the 64-bit hash of level 0, so nothing is guessed, and one entry
 * serves every pack that holds the same picture. Any size works that D3D12 takes; format as in the game (BC1, BC2, BC3).
 * Until a picture has been read from disk (own thread, at most HD_FRAME_MB a frame are handed over) the game's is shown.
 *
 * File: 64-byte header "INFHDTX1", u32 version 1, u32 count; count entries of 64 bytes (HdEnt); levels of a picture one after
 * the other, tightly packed, bottom-up like the game's, on a 4 KB boundary. HDPACK=0 = off. */
#define HD_FRAME_MB 8
typedef struct { u32 csum, w, h, fmt, W, H, nlev, zero; u64 fnv, off, size, zero2; } HdEnt;
typedef struct { const HdEnt* e; const u8* px; int unit, next; volatile LONG st; volatile u32 seen; } HdPic;   /* st: 0 not asked for, 1 asked for, 2 in memory; seen: frame of the last use */
static HdPic* s_hd = NULL; static int s_hd_n = 0;
static int* volatile s_hd_tab = NULL; static u32 s_hd_mask = 0;
static volatile LONG* s_hd_q = NULL; static volatile LONG s_hd_qw = 0; static HANDLE s_hd_ev = NULL;

static u64 hd_need(const HdEnt* e)
{
    u64 n = 0; for (u32 l = 0; l < e->nlev; l++) n += pm_bytes(pm_lev(e->W, l), pm_lev(e->H, l), e->fmt); return n;
}
static int hd_open(int unit, const char* dir)   /* number of pictures, 0 = none */
{
    char p[MAX_PATH * 2 + 32]; snprintf(p, sizeof p, "%s\\textures.hdp", dir);
    if (GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES) return 0;
    { const char* e = getenv("HDPACK"); if (e && *e == '0') return 0; }
    HANDLE f = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL), m = NULL; LARGE_INTEGER sz; const u8* v = NULL; sz.QuadPart = 0;
    if (f != INVALID_HANDLE_VALUE && GetFileSizeEx(f, &sz) && sz.QuadPart >= 128 && (m = CreateFileMappingA(f, NULL, PAGE_READONLY, 0, 0, NULL))) v = (const u8*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    if (m) CloseHandle(m);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    u32 ver = 0, n = 0; if (v) { memcpy(&ver, v + 8, 4); memcpy(&n, v + 12, 4); }
    if (!v || memcmp(v, "INFHDTX1", 8) || ver != 1u || !n || n > 1000000u || 64ull + 64ull * n > (u64)sz.QuadPart) { if (v) UnmapViewOfFile(v); fprintf(stderr, "[HDPACK] not a texture pack of this version: %s%c", p, 10); return 0; }
    HdPic* a = (HdPic*)realloc(s_hd, sizeof *a * ((size_t)s_hd_n + n)); if (!a) { UnmapViewOfFile(v); return 0; }
    s_hd = a; int ok = 0;
    for (u32 i = 0; i < n; i++) {
        const HdEnt* e = (const HdEnt*)(v + 64) + i;
        if (e->fmt < 0x86u || e->fmt > 0x88u || !e->w || !e->h || e->W < e->w || e->H < e->h || e->W > 8192u || e->H > 8192u || (e->W & 3u) || (e->H & 3u) || !e->nlev || e->nlev > 13u ||
            pm_lev(e->W, e->nlev - 1u) < 4u || pm_lev(e->H, e->nlev - 1u) < 4u || e->size != hd_need(e) || e->off > (u64)sz.QuadPart || e->size > (u64)sz.QuadPart - e->off) continue;
        HdPic* q = &s_hd[s_hd_n + ok++]; memset(q, 0, sizeof *q); q->e = e; q->px = v + e->off; q->unit = unit;
    }
    s_hd_n += ok;
    if (ok != (int)n) fprintf(stderr, "[HDPACK] %d of %u pictures of %s are damaged and left out%c", (int)n - ok, n, p, 10);
    if (!ok) UnmapViewOfFile(v);
    return ok;
}
static int hd_shared(int a, int b)   /* at least half of the smaller of two packs is in both */
{
    int na = 0, nb = 0, both = 0; for (int i = 0; i < s_hd_n; i++) { na += s_hd[i].unit == a; nb += s_hd[i].unit == b; }
    if (!na || !nb) return 0;
    const int few = na < nb ? a : b, other = few == a ? b : a, n = na < nb ? na : nb, step = n > 256 ? n / 256 : 1; int seen = 0, at = 0;
    for (int i = 0; i < s_hd_n; i++) if (s_hd[i].unit == few && at++ % step == 0) { seen++;
        for (int k = 0; k < s_hd_n; k++) if (s_hd[k].unit == other && s_hd[k].e->csum == s_hd[i].e->csum && s_hd[k].e->fnv == s_hd[i].e->fnv) { both++; break; } }
    return both * 2 >= seen;
}
static DWORD WINAPI hd_thread(LPVOID a)   /* brings the pages of asked-for pictures into memory */
{
    (void)a; SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); int r = 0, shown = 0; u64 sent = 0, total = 0; u32 fr = 0;
    for (;;) {
        const LONG i = r < s_hd_n ? InterlockedExchangeAdd(&s_hd_q[r], 0) : 0;
        if (!i) { if (r >= s_hd_n) return 0; WaitForSingleObject(s_hd_ev, 1000); continue; }
        HdPic* q = &s_hd[i - 1]; u32 x = 0; for (u64 o = 0; o < q->e->size; o += 4096u) x += *(const volatile u8*)(q->px + o);
        const u32 now = *(volatile u32*)&s_tex_frame; if (now != fr) { fr = now; sent = 0; }
        if (sent && sent + q->e->size > ((u64)HD_FRAME_MB << 20)) { for (int k = 0; k < 200 && *(volatile u32*)&s_tex_frame == fr; k++) Sleep(1); fr = *(volatile u32*)&s_tex_frame; sent = 0; }
        sent += q->e->size; total += q->e->size; InterlockedExchange(&q->st, 2); r++;
        if (++shown <= 40 || (shown & (shown - 1)) == 0) fprintf(stderr, "[HDPACK] %d in use (%llu MB): %ux%u -> %ux%u%c", shown, (unsigned long long)(total >> 20), q->e->w, q->e->h, q->e->W, q->e->H, 10);
        (void)x;
    }
}
static void hd_ready(void)   /* all mods listed */
{
    if (!s_hd_n) return;
    u32 cap = 64; while (cap < (u32)s_hd_n * 4u) cap *= 2u;
    int* t = (int*)calloc(cap, sizeof(int)); s_hd_q = (volatile LONG*)calloc((size_t)s_hd_n, sizeof(LONG)); s_hd_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!t || !s_hd_q || !s_hd_ev) return;
    for (int i = s_hd_n - 1; i >= 0; i--) { const u32 k = s_hd[i].e->csum & (cap - 1u); s_hd[i].next = t[k]; t[k] = i + 1; }   /* backwards: the first mod wins */
    HANDLE h = CreateThread(NULL, 0, hd_thread, NULL, 0, NULL); if (!h) return;
    CloseHandle(h); fprintf(stderr, "[HDPACK] %d larger pictures ready to use%c", s_hd_n, 10);
    s_hd_mask = cap - 1u; MemoryBarrier(); s_hd_tab = t;
}
static inline int hd_same(const HdPic* q, u32 w, u32 h, u32 basef, u32 cs) { return q->e->csum == cs && q->e->w == w && q->e->h == h && q->e->fmt == basef && s_pm_unit[q->unit].on; }
/* What the HD pictures add to the cached checksum. The checksum alone can stand for several pictures (it reads only the alpha of
 * large BC3 ones), so this covers all of them: it changes when one arrives or a mod is switched. */
static inline u32 hd_key(u32 w, u32 h, u32 basef, int cube, u32 cs)
{
    const int* const t = s_hd_tab; u32 k = 0; if (!t || cube || basef < 0x86u || basef > 0x88u) return 0;
    for (int i = t[cs & s_hd_mask]; i; i = s_hd[i - 1].next) if (hd_same(&s_hd[i - 1], w, h, basef, cs)) { s_hd[i - 1].seen = *(volatile u32*)&s_tex_frame;
        k += ((s_hd[i - 1].st == 2 ? 0x48440001u : 0x48450001u) + (u32)i) * 2654435761u;   /* not read yet counts too: a pack switched on during play was never asked for, as nothing seemed to have changed */ }
    return k;
}
static int pi_ours(u32 w, u32 h, u32 cs);   /* rsx_padicons.h */
/* the picture for these bytes; asks for it when it is not in memory yet (NULL until then) */
static const HdPic* hd_take(u32 w, u32 h, u32 basef, u32 cs, const u8* src, u32 nb)
{
    const int* const t = s_hd_tab; if (!t || basef < 0x86u || basef > 0x88u || nb != pm_bytes(w, h, basef) || pi_ours(w, h, cs)) return NULL;
    u64 fn = 0; int have = 0;
    for (int i = t[cs & s_hd_mask]; i; i = s_hd[i - 1].next) {
        HdPic* q = &s_hd[i - 1]; if (!hd_same(q, w, h, basef, cs)) continue;
        if (!have) { fn = kg_fnv(src, nb); have = 1; }
        if (q->e->fnv != fn) continue;
        if (q->st == 2) return q;
        if (!InterlockedCompareExchange(&q->st, 1, 0)) { InterlockedExchange(&s_hd_q[InterlockedIncrement(&s_hd_qw) - 1], i); SetEvent(s_hd_ev); }
        return NULL;
    }
    return NULL;
}
/* For tools/texture_review.py: the names of the pictures of the last frames, one a line, as the tool writes them. Caller frees. */
static char* hd_names(void)
{
    const u32 now = *(volatile u32*)&s_tex_frame; int n = 0; if (!s_hd_tab) return NULL;
    for (int i = 0; i < s_hd_n; i++) n += s_hd[i].seen && now - s_hd[i].seen <= 8u;
    char* const o = n ? (char*)malloc((size_t)n * 64u + 64u) : NULL; size_t at = 0; if (!o) return NULL;
    for (int i = 0; i < s_hd_n && n > 0; i++) if (s_hd[i].seen && now - s_hd[i].seen <= 8u) { const HdEnt* e = s_hd[i].e; n--;
        at += (size_t)snprintf(o + at, 64, "%08x_%016llx_%ux%u_DXT%u.png%c", e->csum, (unsigned long long)e->fnv, e->w, e->h, e->fmt == 0x86u ? 1u : e->fmt == 0x87u ? 3u : 5u, 10); }
    return o;
}
