/* See movie_sets.h. */
#include "movie_sets.h"
#include <string.h>

typedef struct { uint32_t handle, plane[2][4]; int target, newest; uint32_t used; } Movie;   /* target: being filled, newest: finished; -1 = none */
static Movie s_movie[MOVIE_MAX]; static uint32_t s_use; static char s_busy;
static void lock(void)   { while (__atomic_test_and_set(&s_busy, __ATOMIC_ACQUIRE)) { } }
static void unlock(void) { __atomic_clear(&s_busy, __ATOMIC_RELEASE); }
static uint32_t rd(const uint8_t* m, uint32_t a) { m += a; return (uint32_t)m[0] << 24 | (uint32_t)m[1] << 16 | (uint32_t)m[2] << 8 | m[3]; }

void movie_decode_begin(const uint8_t* mem, uint32_t handle)
{
    handle &= ~0xFu; if (!mem || !handle) return;
    /* BINK +0xBC = its BINKFRAMEBUFFERS: +0x14 = number of the finished set, +0x18 = 2 sets of 4 planes {allocate, address, pitch} */
    const uint32_t fb = rd(mem, handle + 0xBC); if (!fb) return;
    const uint32_t num = rd(mem, fb + 0x14); if (num > 1) return;
    uint32_t p[2][4]; for (uint32_t s = 0; s < 2; s++) for (uint32_t k = 0; k < 4; k++) p[s][k] = rd(mem, fb + 0x18 + 0x30 * s + 12 * k + 4);
    if (!p[0][0] || !p[1][0]) return;   /* only one set: nothing to choose from */
    lock();
    Movie* m = NULL; Movie* old = &s_movie[0];
    for (int i = 0; i < MOVIE_MAX; i++) {
        Movie* const e = &s_movie[i];
        if (e->handle == handle) m = e;
        else if (e->handle && (e->plane[0][0] == p[0][0] || e->plane[0][0] == p[1][0] || e->plane[1][0] == p[0][0] || e->plane[1][0] == p[1][0]))
            memset(e, 0, sizeof *e);   /* a closed movie whose memory is used again */
        if (e->used < old->used) old = e;
    }
    if (!m) { m = old; memset(m, 0, sizeof *m); m->handle = handle; m->newest = -1; }
    if (memcmp(m->plane, p, sizeof p)) { memcpy(m->plane, p, sizeof p); m->newest = -1; }
    m->target = (int)(num ^ 1u); m->used = ++s_use;
    if (m->newest == m->target) m->newest = -1;   /* cannot happen while the two sets alternate; never hand out one that is written to */
    unlock();
}

void movie_decode_done(uint32_t handle)
{
    handle &= ~0xFu; if (!handle) return;
    lock();
    for (int i = 0; i < MOVIE_MAX; i++) if (s_movie[i].handle == handle && s_movie[i].target >= 0) { s_movie[i].newest = s_movie[i].target; s_movie[i].target = -1; }
    unlock();
}

uint32_t movie_finished_plane(uint32_t off, uint8_t pin[MOVIE_MAX])
{
    if (!off) return off;
    lock();
    for (int i = 0; i < MOVIE_MAX; i++) if (s_movie[i].handle) for (int s = 0; s < 2; s++) for (int k = 0; k < 4; k++) if (s_movie[i].plane[s][k] == off) {
        if (!pin[i] && s_movie[i].newest >= 0) pin[i] = (uint8_t)(s_movie[i].newest + 1);
        const uint32_t r = pin[i] ? s_movie[i].plane[pin[i] - 1][k] : off;
        unlock(); return r ? r : off;
    }
    unlock(); return off;
}
