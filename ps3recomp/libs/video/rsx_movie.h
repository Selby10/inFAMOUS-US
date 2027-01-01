/* Movie pictures without tearing (issue 38). Included by rsx_d3d12_backend.c.
 *
 * Two faults, both only visible above the console's 30 FPS:
 * 1. The game draws a set of planes the decoder may still be filling. movie_sets.h names the newest finished set, which is used instead.
 * 2. The FIFO thread reads the commands and the render thread fetches the texture up to two frames later; by then the planes may hold the
 *    next picture. So the planes are copied where the command is read. (The check whether a texture has changed also read the memory once
 *    more after the copy, took the finished picture for the copied one, and left the torn one on screen.)
 *
 * One copy per plane and frame. MOVIE_SNAP=0 = as before. MOVIE_LOG=1 (test): what was drawn and what was uploaded, in 45 stripes. */
#include "movie_sets.h"
#define MV_N 16
typedef struct { u32 off, w, h, cap; u8* px; } MvPlane;
static MvPlane s_mv[3][MV_N]; static volatile LONG s_mv_n[3]; static u8 s_mv_pin[3][MOVIE_MAX]; static SRWLOCK s_mv_lock = SRWLOCK_INIT;
static int mv_on(void) { static int v = -1; if (__builtin_expect(v < 0, 0)) { const char* e = getenv("MOVIE_SNAP"); v = !(e && *e == '0'); } return v; }
static int mv_logging(void) { static int v = -1; if (__builtin_expect(v < 0, 0)) { const char* e = getenv("MOVIE_LOG"); v = e && *e == '1'; } return v; }
static void mv_log(char what, int slot, u32 off, u32 w, u32 h, const u8* px, u32 pitch)
{
    if (w < 640) return;
    LARGE_INTEGER q, f; QueryPerformanceCounter(&q); QueryPerformanceFrequency(&f);
    char b[640]; int n = snprintf(b, sizeof b, "[MVL] %c %.3f %d %08X %u", what, (double)q.QuadPart * 1000.0 / (double)f.QuadPart, slot, off, w);
    if (px) for (u32 k = 0; k < 45; k++) { u64 x = 1469598103934665603ull;
        for (u32 y = h * k / 45; y < h * (k + 1) / 45; y++) for (u32 i = 0; i + 8 <= w; i += 8) { u64 v; memcpy(&v, px + (size_t)y * pitch + i, 8); x = (x ^ v) * 1099511628211ull; x ^= x >> 31; }
        n += snprintf(b + n, sizeof b - n, " %08X", (u32)x); }
    fprintf(stderr, "%s%c", b, 10);
}
/* test: the upload goes through ordinary memory, so that exactly what was uploaded can be written down afterwards */
static u8* s_mv_tmp; static u32 s_mv_cap;
static void mv_test_copy(const u8* src, void* dst, u32 pitch, u32 w, u32 h)
{
    if (s_mv_cap < w * h) { free(s_mv_tmp); s_mv_tmp = (u8*)malloc(w * h); s_mv_cap = w * h; }
    memcpy(s_mv_tmp, src, w * h); for (u32 y = 0; y < h; y++) memcpy((u8*)dst + (size_t)y * pitch, s_mv_tmp + (size_t)y * w, w);
}
static void mv_test_up(int slot, u32 off, u32 w, u32 h) { if (w >= 640) mv_log('U', slot, off, w, h, s_mv_tmp, w); }
/* FIFO thread or a chunk worker: a movie plane is bound for the batch being recorded */
static void mv_bind(u32 off, u32 w, u32 h)
{
    extern uint8_t* vm_base; const u32 nb = w * h; if (!off || !nb || (u64)off + nb > 0x100000000ull) return;
    if (!mv_on()) { if (mv_logging()) mv_log('F', -1, off, w, h, vm_base + off, w); return; }
    AcquireSRWLockExclusive(&s_mv_lock);
    const int par = s_d3d.vp_parity; const LONG n = s_mv_n[par]; LONG i = 0;
    while (i < n && (s_mv[par][i].off != off || s_mv[par][i].w != w || s_mv[par][i].h != h)) i++;
    if (i == n && n < MV_N) {
        MvPlane* const m = &s_mv[par][n];
        if (m->cap < nb) { free(m->px); m->px = (u8*)malloc(nb); m->cap = m->px ? nb : 0; }
        if (m->px) {
            u32 src = movie_finished_plane(off, s_mv_pin[par]); if ((u64)src + nb > 0x100000000ull) src = off;
            memcpy(m->px, vm_base + src, nb); if (mv_logging()) mv_log('F', -1, off, w, h, m->px, w);
            m->off = off; m->w = w; m->h = h; InterlockedExchange(&s_mv_n[par], n + 1);
        }
    }
    ReleaseSRWLockExclusive(&s_mv_lock);
}
static void mv_reset(int par) { memset(s_mv_pin[par], 0, sizeof s_mv_pin[par]); InterlockedExchange(&s_mv_n[par], 0); }   /* nobody reads this batch any more */
/* render thread: the copy that belongs to the batch being drawn, or NULL */
static const u8* mv_take(u32 off, u32 w, u32 h)
{
    const MvPlane* const m = s_mv[s_rf_parity]; const LONG n = s_mv_n[s_rf_parity];
    for (LONG i = 0; i < n; i++) if (m[i].off == off && m[i].w == w && m[i].h == h) return m[i].px;
    return NULL;
}
