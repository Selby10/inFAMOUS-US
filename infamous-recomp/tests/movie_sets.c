/* Standalone regression test of which movie picture is drawn: cc tests/movie_sets.c -o movie_sets_test (tools/tests/test_movie_sets.py) */
#undef NDEBUG
#include "../../ps3recomp/libs/video/movie_sets.c"
#include <assert.h>

static uint8_t mem[0x8000];
static void wr(uint32_t a, uint32_t v) { mem[a] = (uint8_t)(v >> 24); mem[a + 1] = (uint8_t)(v >> 16); mem[a + 2] = (uint8_t)(v >> 8); mem[a + 3] = (uint8_t)v; }
static void movie(uint32_t h, uint32_t fb, uint32_t base) { wr(h + 0xBC, fb); wr(fb + 0x14, 0); for (uint32_t s = 0; s < 2; s++) for (uint32_t k = 0; k < 3; k++) wr(fb + 0x18 + 0x30 * s + 12 * k + 4, base + 0x1000 * s + 0x100 * k); }
static uint32_t draw(uint32_t off) { uint8_t pin[MOVIE_MAX] = {0}; return movie_finished_plane(off, pin); }

int main(void)
{
    const uint32_t H = 0x1000, F = 0x2000, A = 0x100000, B = A + 0x1000;
    movie(H, F, A);
    assert(draw(A) == A);                                   /* unknown: as the game wants it */
    movie_decode_begin(mem, H | 6); assert(draw(B) == B);   /* nothing finished yet */
    movie_decode_done(H); assert(draw(A) == B && draw(B) == B && draw(B + 0x200) == B + 0x200);
    wr(F + 0x14, 1); movie_decode_begin(mem, H | 6);        /* A is being filled and the game already draws it */
    assert(draw(A) == B && draw(A + 0x100) == B + 0x100);
    uint8_t pin[MOVIE_MAX] = {0};
    assert(movie_finished_plane(A, pin) == B);
    movie_decode_done(H | 6);                               /* in the middle of a frame: its other planes come from the same picture */
    assert(movie_finished_plane(A + 0x100, pin) == B + 0x100 && draw(A + 0x100) == A + 0x100);
    movie_decode_done(H); assert(draw(B) == A);             /* reported twice */
    assert(draw(0x500000) == 0x500000 && draw(0) == 0);

    movie(0x3000, 0x4000, 0x200000); movie_decode_begin(mem, 0x3000); movie_decode_done(0x3000);   /* a second movie at the same time */
    assert(draw(0x200000) == 0x201000 && draw(B) == A);
    movie(0x5000, 0x6000, A); movie_decode_begin(mem, 0x5000); assert(draw(A) == A && draw(B) == B);   /* a new one in the first one's memory */
    for (uint32_t i = 0; i < 20; i++) { movie(0x3000, 0x4000, 0x300000 + i * 0x10000); movie_decode_begin(mem, 0x3000); movie_decode_done(0x3000); }
    assert(draw(0x430000) == 0x431000 && draw(0x300000) == 0x300000);
    return 0;
}
