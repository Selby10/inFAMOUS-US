/* PICTURE MODS (included by rsx_d3d12_backend.c): mods made for the PS3 game that replace pictures.
 *
 * A mod is a folder in mods\ with  texture_patches\<pack>.xpp\...\<place>_<w>x<h>_DXT<n>_m<levels>.dds  somewhere inside;
 * every texture_patches folder is one row of the settings menu's Mods tab (a mod with options has one per option). Nothing
 * of a mod is part of this port and no game file is changed: the picture is swapped when the renderer uploads it.
 *
 * <place> is the picture's place inside the pack of the digital version the mods are made for. Our packs hold the same
 * pictures in the same size classes, but pictures of equal size are shuffled, so the place alone says nothing. Which of our
 * pictures a file replaces comes from, in this order:
 *   1. mods\places.txt, lines "<pack>.xpp <place> <our place>" (hex): corrections by hand
 *   2. s_pm_known: places checked by eye (checksum + 64-bit hash of our level 0)
 *   3. likeness: the mod's pictures of one pack and size are compared with ours of that size and assigned together, each of
 *      ours at most once, for the highest total. Below PM_MIN a picture is left out. Runs once on its own thread; the
 *      result is kept in shadercache\picmods.txt until the mods or places.txt change.
 * The DDS files are upright, the game stores pictures bottom-up. PICMODS=0 = off. */
#include <ctype.h>
#define PM_UNITS 64                 /* rows in the menu (MOD_N in rsx_ui_overlay.c) */
#define PM_PICS  4096
#define PM_MIN   0.30f
typedef struct { const char* pack; u32 place, csum; u64 fnv; } PmKnown;
static const PmKnown s_pm_known[] = {
#include "rsx_picmods_known.h"
};
static int s_pm_nknown = (int)(sizeof s_pm_known / sizeof s_pm_known[0]);
typedef struct { char name[96], key[72], dir[MAX_PATH * 2]; volatile LONG on; int total, found, other;  int hd; } PmUnit;   /* other: for a pack we do not have */
typedef struct { int unit, how, next; u32 place, w, h, fmt, nlev, csum, ours; u64 fnv; float score; char pack[40]; u8* px; u32 lofs[14]; } PmPic;   /* how: 0 none, 1 by hand, 2 known, 3 likeness */
static PmUnit s_pm_unit[PM_UNITS]; static int s_pm_nunit = 0;
static PmPic* s_pm_pic = NULL; static int s_pm_npic = 0;
static volatile LONG s_pm_state = 0;      /* 0 not started, 1 looking for mods, 2 mods listed */
static int* volatile s_pm_tab = NULL;     /* checksum -> first picture + 1; set once, when everything is loaded */
static u32 s_pm_mask = 0;
static u64 s_pm_sig = 0xCBF29CE484222325ULL;   /* names, sizes and dates of the mods' files */
static char s_pm_root[3][MAX_PATH * 2]; static int s_pm_nroot = 0;
static int hd_open(int unit, const char* dir); static int hd_shared(int a, int b); static void hd_ready(void);   /* rsx_hdpack.h */
static u8* prep_read_pack(const char* name, u32* len);   /* rsx_pso_prep.h */

static u32 pm_lev(u32 v, u32 l) { v >>= l; return v ? v : 1u; }
static u32 pm_bytes(u32 w, u32 h, u32 fmt) { return ((w + 3u) / 4u) * ((h + 3u) / 4u) * (fmt == 0x86u ? 8u : 16u); }
/* one level upside down without re-encoding: block rows and the texel rows inside every block swap */
static void pm_flip(u8* d, const u8* s, u32 w, u32 h, u32 fmt)
{
    const u32 bs = fmt == 0x86u ? 8u : 16u, bw = (w + 3u) / 4u, bh = (h + 3u) / 4u, n = h < 4u ? h : 4u;
    for (u32 y = 0; y < bh; y++) for (u32 x = 0; x < bw; x++) {
        const u8* a = s + ((size_t)(bh - 1u - y) * bw + x) * bs; u8* o = d + ((size_t)y * bw + x) * bs;
        memcpy(o, a, bs);
        const u32 c = bs - 4u;
        for (u32 r = 0; r < n; r++) o[c + r] = a[c + n - 1u - r];
        if (fmt == 0x87u) for (u32 r = 0; r < n; r++) memcpy(o + 2u * r, a + 2u * (n - 1u - r), 2);
        if (fmt == 0x88u) {
            u64 v = 0, f = 0; memcpy(&v, a + 2, 6);   /* 16 x 3 bits, a texel row = 12 bits */
            for (u32 r = 0; r < 4u; r++) { const u32 q = r < n ? n - 1u - r : r; f |= ((v >> (12u * q)) & 0xFFFu) << (12u * r); }
            memcpy(o + 2, &f, 6);
        }
    }
}
/* ---- likeness: both pictures at up to 64 texels, whole-picture correlation of transparency and brightness plus the same
 * per 8x8 tile (best 60 % of the tiles, so a repainted part does not spoil the rest) */
typedef struct { int w, h, a; float *A, *P, *H, *G; } PmFeat;   /* A alpha, P brightness x alpha, H / G their fine detail */
static void pm_block(const u8* b, u32 fmt, float px[16][2])   /* brightness, alpha 0..1 */
{
    float al[16]; for (int i = 0; i < 16; i++) al[i] = 1.0f;
    if (fmt == 0x87u) { for (int i = 0; i < 16; i++) al[i] = (float)((b[i / 2] >> ((i & 1) * 4)) & 15) / 15.0f; b += 8; }
    else if (fmt == 0x88u) {
        float t[8]; const int a0 = b[0], a1 = b[1]; u64 v = 0; memcpy(&v, b + 2, 6); t[0] = (float)a0; t[1] = (float)a1;
        if (a0 > a1) for (int i = 1; i < 7; i++) t[i + 1] = (float)((7 - i) * a0 + i * a1) / 7.0f;
        else { for (int i = 1; i < 5; i++) t[i + 1] = (float)((5 - i) * a0 + i * a1) / 5.0f; t[6] = 0.0f; t[7] = 255.0f; }
        for (int i = 0; i < 16; i++) al[i] = t[(v >> (3 * i)) & 7] / 255.0f;
        b += 8;
    }
    const u32 c0 = b[0] | (u32)b[1] << 8, c1 = b[2] | (u32)b[3] << 8; u32 ix; memcpy(&ix, b + 4, 4); float l[4], ta = 1.0f;
    const float l0 = ((float)(c0 >> 11) / 31.0f + (float)((c0 >> 5) & 63) / 63.0f + (float)(c0 & 31) / 31.0f) / 3.0f;
    const float l1 = ((float)(c1 >> 11) / 31.0f + (float)((c1 >> 5) & 63) / 63.0f + (float)(c1 & 31) / 31.0f) / 3.0f;
    l[0] = l0; l[1] = l1;
    if (fmt != 0x86u || c0 > c1) { l[2] = (2.0f * l0 + l1) / 3.0f; l[3] = (l0 + 2.0f * l1) / 3.0f; } else { l[2] = 0.5f * (l0 + l1); l[3] = 0.0f; ta = 0.0f; }
    for (int i = 0; i < 16; i++) { const u32 k = (ix >> (2 * i)) & 3u; px[i][0] = l[k]; px[i][1] = k == 3u && ta == 0.0f ? 0.0f : al[i]; }
}
static void pm_detail(const float* x, float* o, int w, int h)
{
    for (int y = 0; y < h; y++) for (int c = 0; c < w; c++)
        o[y * w + c] = x[y * w + c] - 0.25f * (x[((y + 1) % h) * w + c] + x[((y + h - 1) % h) * w + c] + x[y * w + (c + 1) % w] + x[y * w + (c + w - 1) % w]);
}
static int pm_feat(PmFeat* f, const u8* p, u32 w, u32 h, u32 fmt)   /* p: level 0, bottom-up */
{
    memset(f, 0, sizeof *f);
    const u32 m = w > h ? w : h, sx = m > 64u ? (m + 63u) / 64u : 1u, sy = h < sx ? h : sx, s1 = w < sx ? w : sx, W = w / s1, H = h / sy, bs = fmt == 0x86u ? 8u : 16u, bw = (w + 3u) / 4u;
    const size_t n = (size_t)W * H; float* v = (float*)calloc(n * 5u, sizeof(float)); if (!v) return 0;
    float* L = v + 4 * n; f->w = (int)W; f->h = (int)H; f->A = v; f->P = v + n; f->H = v + 2 * n; f->G = v + 3 * n;
    for (u32 by = 0; by < (h + 3u) / 4u; by++) for (u32 bx = 0; bx < bw; bx++) {
        float px[16][2]; pm_block(p + ((size_t)by * bw + bx) * bs, fmt, px);
        for (u32 i = 0; i < 16u; i++) { const u32 x = bx * 4u + (i & 3u), y = by * 4u + (i >> 2);
            if (x >= W * s1 || y >= H * sy) continue;
            const size_t k = (size_t)(y / sy) * W + x / s1; L[k] += px[i][0]; f->A[k] += px[i][1]; }
    }
    const float q = 1.0f / (float)(s1 * sy); double sa = 0, sq = 0;
    for (size_t k = 0; k < n; k++) { L[k] *= q; f->A[k] *= q; sa += f->A[k]; sq += (double)f->A[k] * f->A[k]; }
    f->a = sqrt(fabs(sq / (double)n - (sa / (double)n) * (sa / (double)n))) > 0.02;
    for (size_t k = 0; k < n; k++) f->P[k] = f->a ? L[k] * f->A[k] : L[k];
    pm_detail(f->P, f->H, (int)W, (int)H); if (f->a) pm_detail(f->A, f->G, (int)W, (int)H);
    return 1;
}
static float pm_corr(const float* x, const float* y, int n)
{
    double mx = 0, my = 0, xy = 0, xx = 0, yy = 0;
    for (int i = 0; i < n; i++) { mx += x[i]; my += y[i]; }
    mx /= n; my /= n;
    for (int i = 0; i < n; i++) { const double a = x[i] - mx, b = y[i] - my; xy += a * b; xx += a * a; yy += b * b; }
    const double q = sqrt(xx * yy); return q > 1e-6 ? (float)(xy / q) : 0.0f;
}
static int pm_cmpf(const void* a, const void* b) { const float x = *(const float*)a, y = *(const float*)b; return x < y ? 1 : x > y ? -1 : 0; }
/* best 60 % of the tiles; *wt = share of tiles with something in them; alpha: tiles empty in both must agree in height */
static float pm_tiles(const float* x, const float* y, int w, int h, int alpha, float* wt)
{
    int t = 8; if (w < t) t = w; if (h < t) t = h;
    const int tw = w / t, th = h / t; const float fl = 0.02f * (float)t; int n = 0, same = 0, agree = 0; float* c = (float*)malloc(sizeof(float) * (size_t)(tw * th));
    if (!c) { *wt = 1.0f; return 0.0f; }
    for (int b = 0; b < th; b++) for (int a = 0; a < tw; a++) {
        float mx = 0, my = 0, xy = 0, xx = 0, yy = 0;
        for (int j = 0; j < t; j++) for (int i = 0; i < t; i++) { const int k = (b * t + j) * w + a * t + i; mx += x[k]; my += y[k]; }
        mx /= (float)(t * t); my /= (float)(t * t);
        for (int j = 0; j < t; j++) for (int i = 0; i < t; i++) { const int k = (b * t + j) * w + a * t + i; const float p = x[k] - mx, q = y[k] - my; xy += p * q; xx += p * p; yy += q * q; }
        xx = sqrtf(xx); yy = sqrtf(yy);
        if (xx <= fl && yy <= fl) { same++; if (fabsf(mx - my) < 0.06f) agree++; continue; }
        const float r = xx > fl && yy > fl ? xy / (xx * yy) : 0.0f; c[n++] = alpha ? r : fabsf(r);
    }
    float r = 0; const int k = (int)((float)n * 0.6f) > 1 ? (int)((float)n * 0.6f) : 1;
    if (n) { qsort(c, (size_t)n, sizeof *c, pm_cmpf); for (int i = 0; i < k; i++) r += c[i]; r /= (float)k; }
    free(c); *wt = (float)n / (float)(tw * th); if (*wt < 0.15f) *wt = 0.15f;
    return alpha && same ? r * (float)agree / (float)same : r;
}
static float pm_like(const PmFeat* f, const PmFeat* g)
{
    if (f->w != g->w || f->h != g->h) return 0.0f;
    const int n = f->w * f->h, a = f->a && g->a; float wa = 0.0f, wp, ta = 0.0f;
    if (a) ta = pm_tiles(f->A, g->A, f->w, f->h, 1, &wa); else if (f->a || g->a) wa = 1.0f;
    const float tp = pm_tiles(f->P, g->P, f->w, f->h, 0, &wp);
    const float ca = a ? pm_corr(f->A, g->A, n) : 0.0f, cp = fabsf(pm_corr(f->P, g->P, n)), ch = fabsf(pm_corr(f->H, g->H, n)), cg = a ? pm_corr(f->G, g->G, n) : 0.0f;
    return 0.65f * (ta * wa + tp * wp) / (wa + wp) + 0.2f * (ca > cp ? ca : cp) + 0.15f * (cg > ch ? cg : ch);
}
/* highest total over an n x m table, every row and column once at most (n <= m); r[row] = column */
static int pm_assign(const float* c, int n, int m, int* r)
{
    float *u = (float*)calloc((size_t)(n + 1 + 2 * (m + 1)), sizeof(float)), *v = u + n + 1, *mv = v + m + 1; int *p = (int*)calloc((size_t)(3 * (m + 1)), sizeof(int)), *way = p + m + 1, *us = way + m + 1;
    if (!u || !p) { free(u); free(p); return 0; }
    for (int i = 1; i <= n; i++) {
        int j0 = 0; p[0] = i; for (int j = 0; j <= m; j++) { mv[j] = 1e9f; us[j] = 0; }
        do {
            us[j0] = 1; const int i0 = p[j0]; float de = 1e9f; int j1 = 0;
            for (int j = 1; j <= m; j++) if (!us[j]) { const float q = -c[(size_t)(i0 - 1) * m + j - 1] - u[i0] - v[j]; if (q < mv[j]) { mv[j] = q; way[j] = j0; } if (mv[j] < de) { de = mv[j]; j1 = j; } }
            for (int j = 0; j <= m; j++) if (us[j]) { u[p[j]] += de; v[j] -= de; } else mv[j] -= de;
            j0 = j1;
        } while (p[j0]);
        do { const int j1 = way[j0]; p[j0] = p[j1]; j0 = j1; } while (j0);
    }
    for (int j = 1; j <= m; j++) if (p[j]) r[p[j] - 1] = j - 1;
    free(u); free(p); return 1;
}
/* ---- the pictures of one of our packs: 48-byte records with this end */
typedef struct { u32 off, w, h, fmt; } PmOur;
static u32 pm_be(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static int pm_catalog(const u8* d, u32 len, PmOur** out)
{
    static const u8 tail[12] = { 0x00, 0x03, 0x01, 0x01, 0x80, 0x07, 0x80, 0x00, 0x00, 0x00, 0xAA, 0xE4 };
    if (len < 0x40u) return 0;
    const u32 base = pm_be(d + 0x28); int n = 0, cap = 0; PmOur* a = NULL; u32 t0; memcpy(&t0, tail, 4);
    for (u32 k = 0x24; k + 12u <= len; k += 4) {
        u32 v; memcpy(&v, d + k, 4); if (v != t0 || memcmp(d + k, tail, 12)) continue;
        PmOur o = { pm_be(d + k - 8), pm_be(d + k - 0x24), pm_be(d + k - 0x20), d[k - 2] };
        if (o.fmt < 0x86u || o.fmt > 0x88u || !o.w || !o.h || o.w > 4096u || o.h > 4096u || (u64)base + o.off + pm_bytes(o.w, o.h, o.fmt) > len) continue;
        int dup = 0; for (int i = 0; i < n && !dup; i++) dup = a[i].off == o.off;
        if (dup) continue;
        if (n == cap) { PmOur* q = (PmOur*)realloc(a, sizeof *a * (size_t)(cap = cap ? cap * 2 : 512)); if (!q) break; a = q; }
        a[n++] = o;
    }
    *out = a; return n;
}
/* the pictures of one pack that are still without a counterpart */
static void pm_match_pack(const char* pack)
{
    const ULONGLONG t0 = GetTickCount64(); u32 len = 0; u8* d = prep_read_pack(pack, &len); PmOur* o = NULL; const int no = d ? pm_catalog(d, len, &o) : 0;
    if (!no) { for (int i = 0; i < s_pm_npic; i++) if (!s_pm_pic[i].how && !strcmp(s_pm_pic[i].pack, pack)) s_pm_pic[i].how = -1; free(o); free(d); return; }
    const u32 base = pm_be(d + 0x28); u8* used = (u8*)calloc(1, (size_t)no); int tried = 0, ok = 0;
    u32* cs = (u32*)calloc((size_t)no, 4); u64* fn = (u64*)calloc((size_t)no, 8);
    if (used && cs && fn) {
        for (int j = 0; j < no; j++) {
            const u32 nb = pm_bytes(o[j].w, o[j].h, o[j].fmt); cs[j] = tex_csum(d + base + o[j].off, nb);
            for (int k = 0; k < s_pm_nknown && !fn[j]; k++) if (!strcmp(s_pm_known[k].pack, pack) && s_pm_known[k].csum == cs[j]) { fn[j] = kg_fnv(d + base + o[j].off, nb); used[j] = fn[j] == s_pm_known[k].fnv; }
        }
        for (int i = 0; i < s_pm_npic; i++) { PmPic* p = &s_pm_pic[i];   /* corrections by hand: only the place is given */
            if (p->how != 1 || strcmp(p->pack, pack)) continue;
            for (int j = 0; j < no; j++) if (o[j].off == p->ours) { if (o[j].w == p->w && o[j].h == p->h && o[j].fmt == p->fmt) { p->csum = cs[j]; p->fnv = kg_fnv(d + base + o[j].off, pm_bytes(p->w, p->h, p->fmt)); used[j] = 1; } }
            if (!p->fnv) { p->how = -1; fprintf(stderr, "[PICMODS] places.txt: %s has no %ux%u picture at %x%c", pack, p->w, p->h, p->ours, 10); } }
        for (int i = 0; i < s_pm_npic; i++) {   /* one size class after the other */
            if (s_pm_pic[i].how || strcmp(s_pm_pic[i].pack, pack)) continue;
            const u32 w = s_pm_pic[i].w, h = s_pm_pic[i].h, fmt = s_pm_pic[i].fmt; int n = 0, m = 0;
            u32* pl = (u32*)malloc(4u * (size_t)s_pm_npic); int* co = (int*)malloc(sizeof(int) * (size_t)no); PmFeat* of = (PmFeat*)calloc((size_t)no, sizeof(PmFeat));
            for (int q = i; pl && q < s_pm_npic; q++) { const PmPic* p = &s_pm_pic[q]; if (p->how || strcmp(p->pack, pack) || p->w != w || p->h != h || p->fmt != fmt) continue; int k = 0; while (k < n && pl[k] != p->place) k++; if (k == n) pl[n++] = p->place; }
            for (int j = 0; co && of && j < no; j++) if (!used[j] && o[j].w == w && o[j].h == h && o[j].fmt == fmt && pm_feat(&of[m], d + base + o[j].off, w, h, fmt)) co[m++] = j;
            const int mt = m + n; float* sc = (float*)calloc((size_t)n * (size_t)mt + 1u, sizeof(float)); int* r = (int*)malloc(sizeof(int) * (size_t)(n + 1));
            if (pl && co && of && sc && r) {
                for (int q = i; q < s_pm_npic; q++) { PmPic* p = &s_pm_pic[q]; if (p->how || strcmp(p->pack, pack) || p->w != w || p->h != h || p->fmt != fmt) continue;
                    int k = 0; while (pl[k] != p->place) k++;
                    PmFeat f; if (!p->px || !pm_feat(&f, p->px, w, h, fmt)) continue;
                    for (int j = 0; j < m; j++) { const float s = pm_like(&f, &of[j]); if (s > sc[(size_t)k * mt + j]) sc[(size_t)k * mt + j] = s; }
                    free(f.A); }
                for (int k = 0; k < n; k++) for (int j = m; j < mt; j++) sc[(size_t)k * mt + j] = PM_MIN;   /* rather nothing than something this unlike */
                if (n && pm_assign(sc, n, mt, r)) for (int q = i; q < s_pm_npic; q++) { PmPic* p = &s_pm_pic[q]; if (p->how || strcmp(p->pack, pack) || p->w != w || p->h != h || p->fmt != fmt) continue;
                    int k = 0; while (pl[k] != p->place) k++;
                    tried++;
                    if (r[k] >= m) { p->how = -1; for (int j = 0; j < m; j++) if (sc[(size_t)k * mt + j] > p->score) p->score = sc[(size_t)k * mt + j]; continue; }
                    const int j = co[r[k]]; p->how = 3; p->ours = o[j].off; p->csum = cs[j]; p->fnv = kg_fnv(d + base + o[j].off, pm_bytes(w, h, fmt)); p->score = sc[(size_t)k * mt + r[k]]; ok++; }
            }
            for (int j = 0; j < m; j++) free(of[j].A);
            for (int q = i; q < s_pm_npic; q++) { PmPic* p = &s_pm_pic[q]; if (!p->how && !strcmp(p->pack, pack) && p->w == w && p->h == h && p->fmt == fmt) p->how = -1; }
            free(pl); free(co); free(of); free(sc); free(r);
        }
    }
    fprintf(stderr, "[PICMODS] %s: %d of %d pictures recognised among our %d, %llu ms%c", pack, ok, tried, no, (unsigned long long)(GetTickCount64() - t0), 10);
    free(used); free(cs); free(fn); free(o); free(d);
}
/* ---- finding the mods */
static u8* pm_file(const char* path, u32* len, u32 cap)
{
    FILE* f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); const long n = ftell(f); fseek(f, 0, SEEK_SET); u8* b = n > 0 && (u32)n <= cap ? (u8*)malloc((size_t)n + 1u) : NULL;
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f); if (b) { b[n] = 0; *len = (u32)n; } return b;
}
static void pm_text(char* o, size_t cap, const char* s, size_t n)   /* what the menu's font has */
{
    size_t k = 0; for (size_t i = 0; i < n && k + 1 < cap; i++) { const unsigned char c = (unsigned char)s[i]; if (c == '\\' && i + 1 < n) continue; o[k++] = c == '_' ? ' ' : c >= 32 && c < 127 ? (char)c : c >= 0xC0 ? '?' : 0; if (!o[k - 1]) k--; }
    while (k && o[k - 1] == ' ') k--;
    o[k] = 0;
}
static int pm_modname(const char* dir, char* o, size_t cap)   /* "name" of mod.json */
{
    char p[MAX_PATH * 2 + 16]; snprintf(p, sizeof p, "%s\\mod.json", dir); u32 n = 0; char* b = (char*)pm_file(p, &n, 1u << 20); if (!b) return 0;
    char* q = strstr(b, "\"name\""); o[0] = 0;
    if (q && (q = strchr(q + 6, ':')) && (q = strchr(q, '"'))) { char* e = ++q; while (*e && (*e != '"' || e[-1] == '\\')) e++; pm_text(o, cap, q, (size_t)(e - q)); }
    free(b); return o[0] != 0;
}
static void pm_add_file(int unit, const char* path, const char* pack, const char* file, const WIN32_FIND_DATAA* fd)
{
    u32 place, w, h, t, m; int e = 0;
    if (s_pm_npic >= PM_PICS || sscanf(file, "%8x_%ux%u_DXT%u_m%u%n", &place, &w, &h, &t, &m, &e) != 5 || _stricmp(file + e, ".dds") || (t != 1u && t != 3u && t != 5u)) return;
    if (!w || !h || w > 4096u || h > 4096u || (w & 3u) || (h & 3u)) return;
    u32 n = 0; u8* b = pm_file(path, &n, 64u << 20); const u32 fmt = t == 1u ? 0x86u : t == 3u ? 0x87u : 0x88u; u32 hh, hw; char cc[5] = { 'D', 'X', 'T', (char)('0' + t), 0 };
    s_pm_unit[unit].total++;
    if (b && n >= 128u) { memcpy(&hh, b + 12, 4); memcpy(&hw, b + 16, 4); }
    if (!b || n < 128u + pm_bytes(w, h, fmt) || memcmp(b, "DDS ", 4) || memcmp(b + 84, cc, 4) || hh != h || hw != w) { free(b); fprintf(stderr, "[PICMODS] not a %ux%u %s picture: %s%c", w, h, cc, path, 10); return; }
    PmPic* p = &s_pm_pic[s_pm_npic]; memset(p, 0, sizeof *p); p->unit = unit; p->place = place; p->w = w; p->h = h; p->fmt = fmt;
    { size_t i = 0; for (; pack[i] && i + 1 < sizeof p->pack; i++) p->pack[i] = (char)tolower((unsigned char)pack[i]); }
    p->px = (u8*)malloc(n - 128u); u32 at = 0;
    for (u32 l = 0; p->px && l < 13u && l < (m ? m : 1u); l++) {
        const u32 lw = pm_lev(w, l), lh = pm_lev(h, l), nb = pm_bytes(lw, lh, fmt);
        if (128u + at + nb > n || (lh > 4u && (lh & 3u))) break;
        pm_flip(p->px + at, b + 128u + at, lw, lh, fmt); p->lofs[l] = at; p->nlev = l + 1u; at += nb;
        if (lw == 1u && lh == 1u) break;
    }
    free(b); if (!p->px) return;
    s_pm_npic++;
    { const u64 x[4] = { place ^ ((u64)unit << 40), n, (u64)fd->ftLastWriteTime.dwHighDateTime << 32 | fd->ftLastWriteTime.dwLowDateTime, (u64)w << 32 | h };
      for (int i = 0; i < 4; i++) s_pm_sig = (s_pm_sig ^ x[i]) * 0x100000001B3ULL;
      for (const char* c = p->pack; *c; c++) s_pm_sig = (s_pm_sig ^ (u8)*c) * 0x100000001B3ULL; }
}
static void pm_files(int unit, const char* dir, const char* pack, int deep)   /* pack NULL: the folders here are the packs */
{
    char pat[MAX_PATH * 2 + 8]; WIN32_FIND_DATAA fd; snprintf(pat, sizeof pat, "%s\\*", dir); HANDLE h = FindFirstFileA(pat, &fd); if (h == INVALID_HANDLE_VALUE) return;
    do {
        char s[MAX_PATH * 2]; if (fd.cFileName[0] == '.' || strlen(dir) + strlen(fd.cFileName) + 2 >= sizeof s) continue;
        snprintf(s, sizeof s, "%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (deep) pm_files(unit, s, pack ? pack : fd.cFileName, deep - 1); }
        else if (pack) pm_add_file(unit, s, pack, fd.cFileName, &fd);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
static void pm_unit_add(const char* dir, const char* mod, const char* moddir)
{
    if (s_pm_nunit >= PM_UNITS) { fprintf(stderr, "[PICMODS] more than %d mods, left out: %s%c", PM_UNITS, dir, 10); return; }
    PmUnit* u = &s_pm_unit[s_pm_nunit]; memset(u, 0, sizeof *u); snprintf(u->dir, sizeof u->dir, "%s", dir);
    const char* b = strrchr(dir, '\\'); char own[64]; pm_text(own, sizeof own, b ? b + 1 : dir, strlen(b ? b + 1 : dir));
    if (!mod[0]) snprintf(u->name, sizeof u->name, "%s", own); else if (!strcmp(dir, moddir)) snprintf(u->name, sizeof u->name, "%s", mod); else snprintf(u->name, sizeof u->name, "%s: %s", mod, own);
    snprintf(u->key, sizeof u->key, "MOD_%.60s", u->name); for (char* c = u->key; *c; c++) if (!isalnum((unsigned char)*c)) *c = '_';
    for (int i = 0; i < s_pm_nunit; i++) if (!strcmp(s_pm_unit[i].key, u->key)) {   /* two mods of one name: the folder's name tells them apart */
        const char* f = strrchr(moddir[0] ? moddir : dir, '\\'); char fo[64], nm[sizeof u->name]; pm_text(fo, sizeof fo, f ? f + 1 : dir, strlen(f ? f + 1 : dir)); snprintf(nm, sizeof nm, "%s", u->name);
        snprintf(u->name, sizeof u->name, "%.40s (%.40s)", nm, fo); snprintf(u->key, sizeof u->key, "MOD_%.60s", u->name); for (char* c = u->key; *c; c++) if (!isalnum((unsigned char)*c)) *c = '_';
        for (int k = 0; k < s_pm_nunit; k++) if (!strcmp(s_pm_unit[k].key, u->key)) { fprintf(stderr, "[PICMODS] the same mod twice, left out: %s%c", dir, 10); return; }
        break; }
    const char* e = getenv(u->key); u->on = !(e && *e == '0');
    char t[MAX_PATH * 2 + 32]; snprintf(t, sizeof t, "%s\\texture_patches", dir); pm_files(s_pm_nunit, t, NULL, 3);
    const int hd = hd_open(s_pm_nunit, dir); u->total += hd; u->found += hd; u->hd = hd;
    if (hd && !(e && *e)) for (int i = 0; i < s_pm_nunit; i++) if (s_pm_unit[i].on && hd_shared(i, s_pm_nunit)) u->on = 0;   /* the same pictures in two sizes: the first one starts */
    if (u->total) s_pm_nunit++;
}
static void pm_find(const char* dir, const char* mod, const char* moddir, int deep)
{
    char pat[MAX_PATH * 2 + 32], nm[96]; WIN32_FIND_DATAA fd; snprintf(pat, sizeof pat, "%s\\texture_patches", dir);
    char hdp[MAX_PATH * 2 + 32]; snprintf(hdp, sizeof hdp, "%s\\textures.hdp", dir);
    if (pm_modname(dir, nm, sizeof nm)) { mod = nm; moddir = dir; }
    if (GetFileAttributesA(pat) != INVALID_FILE_ATTRIBUTES || GetFileAttributesA(hdp) != INVALID_FILE_ATTRIBUTES) pm_unit_add(dir, mod, moddir);
    if (!deep) return;
    snprintf(pat, sizeof pat, "%s\\*", dir); HANDLE h = FindFirstFileA(pat, &fd); if (h == INVALID_HANDLE_VALUE) return;
    do {
        char s[MAX_PATH * 2]; if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.' || !_stricmp(fd.cFileName, "texture_patches") || strlen(dir) + strlen(fd.cFileName) + 2 >= sizeof s) continue;
        snprintf(s, sizeof s, "%s\\%s", dir, fd.cFileName); pm_find(s, mod, moddir, deep - 1);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
/* ---- which of ours */
static void pm_places(const char* root)   /* places.txt */
{
    char p[MAX_PATH * 2 + 16], ln[256]; snprintf(p, sizeof p, "%s\\places.txt", root); FILE* f = fopen(p, "r"); if (!f) return;
    while (fgets(ln, sizeof ln, f)) { char pk[40]; u32 a, b; if (sscanf(ln, "%39s %x %x", pk, &a, &b) != 3) continue;
        for (char* c = pk; *c; c++) *c = (char)tolower((unsigned char)*c);
        s_pm_sig = (s_pm_sig ^ ((u64)a << 32 | b)) * 0x100000001B3ULL;
        for (int i = 0; i < s_pm_npic; i++) if (s_pm_pic[i].place == a && !strcmp(s_pm_pic[i].pack, pk)) { s_pm_pic[i].how = 1; s_pm_pic[i].ours = b; s_pm_pic[i].fnv = 0; s_pm_pic[i].score = 1.0f; } }
    fclose(f);
}
static int pm_cache_read(const char* path)
{
    FILE* f = fopen(path, "r"); if (!f) return 0;
    char ln[256]; unsigned long long s = 0, fn; int n = 0;
    if (!fgets(ln, sizeof ln, f) || sscanf(ln, "picmods 1 %llx", &s) != 1 || s != s_pm_sig) { fclose(f); return 0; }
    while (fgets(ln, sizeof ln, f)) { char pk[40]; u32 a, o, c; int how; float sc; if (sscanf(ln, "%39s %x %d %x %x %llx %f", pk, &a, &how, &o, &c, &fn, &sc) != 7) continue;
        for (int i = 0; i < s_pm_npic; i++) { PmPic* p = &s_pm_pic[i]; if (p->place == a && !strcmp(p->pack, pk) && p->how != 2) { p->how = how; p->ours = o; p->csum = c; p->fnv = fn; p->score = sc; n++; } } }
    fclose(f); return n;
}
static void pm_cache_write(const char* path)
{
    CreateDirectoryA("shadercache", NULL); FILE* f = fopen(path, "w"); if (!f) return;
    fprintf(f, "picmods 1 %llx\n; pack, place in the mod, how (-1 not found, 1 places.txt, 2 known, 3 likeness), our place, checksum, hash, likeness\n", (unsigned long long)s_pm_sig);
    for (int i = 0; i < s_pm_npic; i++) { const PmPic* p = &s_pm_pic[i]; int dup = 0; for (int k = 0; k < i && !dup; k++) dup = s_pm_pic[k].place == p->place && !strcmp(s_pm_pic[k].pack, p->pack);
        if (!dup) fprintf(f, "%s %08x %d %08x %08x %016llx %.3f\n", p->pack, p->place, p->how, p->ours, p->csum, (unsigned long long)p->fnv, p->score); }
    fclose(f);
}
static DWORD WINAPI pm_thread(LPVOID a)
{
    (void)a; static const char* const cache = "shadercache\\picmods.txt"; SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (int i = 0; i < s_pm_npic; i++) for (int k = 0; k < s_pm_nknown; k++) if (s_pm_known[k].place == s_pm_pic[i].place && !strcmp(s_pm_known[k].pack, s_pm_pic[i].pack)) { s_pm_pic[i].how = 2; s_pm_pic[i].csum = s_pm_known[k].csum; s_pm_pic[i].fnv = s_pm_known[k].fnv; s_pm_pic[i].score = 1.0f; }
    for (int i = 0; i < s_pm_nroot; i++) pm_places(s_pm_root[i]);
    int todo = 0; for (int i = 0; i < s_pm_npic; i++) if (s_pm_pic[i].how < 2) todo++;
    if (todo && !pm_cache_read(cache)) {
        for (int i = 0; i < s_pm_npic; i++) if (s_pm_pic[i].how == 0 || (s_pm_pic[i].how == 1 && !s_pm_pic[i].fnv)) pm_match_pack(s_pm_pic[i].pack);
        pm_cache_write(cache);
    }
    u32 cap = 64; while (cap < (u32)s_pm_npic * 4u) cap *= 2u;
    int* tab = (int*)calloc(cap, sizeof(int)); if (!tab) return 0;
    for (int i = s_pm_npic - 1; i >= 0; i--) { PmPic* p = &s_pm_pic[i]; PmUnit* u = &s_pm_unit[p->unit];   /* backwards: the first mod wins */
        if (p->how > 0 && p->fnv) { u->found++; const u32 k = p->csum & (cap - 1u); p->next = tab[k]; tab[k] = i + 1; }
        else { if (p->score == 0.0f) u->other++; fprintf(stderr, "[PICMODS] no counterpart: %s %08x %ux%u (%s, best likeness %.2f)%c", p->pack, p->place, p->w, p->h, u->name, p->score, 10); } }
    for (int i = 0; i < s_pm_nunit; i++) fprintf(stderr, "[PICMODS] %s: %d of %d pictures, %s (%s)%c", s_pm_unit[i].name, s_pm_unit[i].found, s_pm_unit[i].total, s_pm_unit[i].on ? "on" : "off", s_pm_unit[i].dir, 10);
    s_pm_mask = cap - 1u; MemoryBarrier(); s_pm_tab = tab;
    return 0;
}
static void pm_start(void)
{
    if (s_pm_state == 2) return;
    if (InterlockedCompareExchange(&s_pm_state, 1, 0)) { while (s_pm_state != 2) Sleep(1); return; }
    const char* e = getenv("PICMODS"); char exe[MAX_PATH]; DWORD n = GetModuleFileNameA(NULL, exe, MAX_PATH);
    if (!(e && *e == '0') && n && n < MAX_PATH && (s_pm_pic = (PmPic*)calloc(PM_PICS, sizeof(PmPic)))) {
        char* sl = strrchr(exe, '\\'); if (sl) *sl = 0;
        static const char* const rel[] = { "\\mods", "\\..\\mods", "\\..\\..\\mods" };
        for (int i = 0; i < 3; i++) { char q[MAX_PATH + 32]; snprintf(q, sizeof q, "%s%s", exe, rel[i]);
            if (!GetFullPathNameA(q, sizeof s_pm_root[0], s_pm_root[s_pm_nroot], NULL) || GetFileAttributesA(s_pm_root[s_pm_nroot]) == INVALID_FILE_ATTRIBUTES) continue;
            pm_find(s_pm_root[s_pm_nroot], "", "", 5); s_pm_nroot++; }
        hd_ready();
        if (s_pm_npic) { HANDLE t = CreateThread(NULL, 0, pm_thread, NULL, 0, NULL); if (t) CloseHandle(t); }
    }
    MemoryBarrier(); s_pm_state = 2;
}
/* the mod picture for one of ours (by size, format and checksum of the guest bytes); 0 = none, else index + 1 */
static inline int pm_hit(u32 w, u32 h, u32 basef, int cube, u32 cs)
{
    const int* const t = s_pm_tab; if (!t || cube || basef < 0x86u || basef > 0x88u) return 0;
    for (int i = t[cs & s_pm_mask]; i; i = s_pm_pic[i - 1].next) { const PmPic* p = &s_pm_pic[i - 1]; if (p->csum == cs && p->w == w && p->h == h && p->fmt == basef && s_pm_unit[p->unit].on) return i; }
    return 0;
}
static inline u32 pm_key(int i) { return 0x504D0001u + (u32)i * 2654435761u; }
/* the settings menu */
int rsx_pm_count(void) { pm_start(); return s_pm_nunit; }
const char* rsx_pm_name(int i) { return s_pm_unit[i].name; }
const char* rsx_pm_envkey(int i) { return s_pm_unit[i].key; }
int rsx_pm_on(int i) { return i >= 0 && i < s_pm_nunit && s_pm_unit[i].on; }
void rsx_pm_set(int i, int on)
{
    if (i < 0 || i >= s_pm_nunit) return;
    s_pm_unit[i].on = on;
    if (on && s_pm_unit[i].hd) for (int k = 0; k < s_pm_nunit; k++) if (k != i && s_pm_unit[k].on && hd_shared(i, k)) s_pm_unit[k].on = 0;
}
const char* rsx_pm_above(int i, int* n)   /* how many of its pictures an upper mod that is on replaces, and the first such mod */
{
    const char* who = NULL; *n = 0; if (!s_pm_tab) return NULL;
    for (int k = 0; k < s_pm_npic; k++) { const PmPic* p = &s_pm_pic[k]; if (p->unit != i || p->how <= 0) continue;
        for (int q = s_pm_tab[p->csum & s_pm_mask]; q; q = s_pm_pic[q - 1].next) { const PmPic* o = &s_pm_pic[q - 1];
            if (o->unit < i && o->csum == p->csum && o->w == p->w && o->h == p->h && o->fmt == p->fmt && s_pm_unit[o->unit].on) { ++*n; if (!who) who = s_pm_unit[o->unit].name; break; } } }
    return who;
}
int rsx_pm_info(int i, int* total, int* found, int* other) { *total = s_pm_unit[i].total; *found = s_pm_unit[i].found; *other = s_pm_unit[i].other; return s_pm_tab != NULL || !s_pm_npic; }
