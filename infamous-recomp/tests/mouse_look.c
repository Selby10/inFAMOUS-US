/* Standalone regression test of the mouse's arithmetic: cc tests/mouse_look.c -lm -o mouse_test (tools/tests/test_mouse_look.py) */
#undef NDEBUG
#include "../../ps3recomp/libs/input/mouse_look.h"
#include <assert.h>

int main(void)
{
    MouseMotion m = {0};
    MouseReader look = {0}, stick = {0};
    long x, y;
    double ms = 1000;
    mouse_add(&m, 99, 99);                                  /* the game does not have the mouse yet */
    mouse_capture(&m, 1);
    assert(!mouse_read(&look, &m, ms, &x, &y) && !mouse_read(&stick, &m, ms, &x, &y));
    mouse_add(&m, 4, -3);
    mouse_add(&m, -1, 2);
    assert(mouse_read(&look, &m, ms += 8, &x, &y) && x == 3 && y == -1);
    assert(!mouse_read(&look, &m, ms += 8, &x, &y) && !x && !y);
    assert(mouse_read(&stick, &m, ms, &x, &y) && x == 3 && y == -1);   /* each reader gets all of it */

    mouse_add(&m, 20, 40);
    mouse_capture(&m, 0);                                   /* menu, Alt or another window */
    mouse_add(&m, 1, 1);
    mouse_capture(&m, 1);
    assert(!mouse_read(&look, &m, ms += 8, &x, &y) && !x && !y);

    mouse_add(&m, 500, 0);                                  /* a cutscene: nobody looked through this camera for a while */
    assert(!mouse_read(&look, &m, ms += 5000, &x, &y) && !x);
    mouse_add(&m, 5, 0);
    assert(mouse_read(&look, &m, ms += 8, &x, &y) && x == 5);

    /* A tap on the aim button, with the hand moving all the while: every count turns the view once */
    MouseReader aim = {0};
    long all = 0;
    const long before = m.dx;
    for (int i = 1; i <= 300; i++) {
        const int aiming = i / 7 % 2;                       /* 7 frames each */
        mouse_add(&m, 3, 0);
        mouse_take_over(aiming ? &aim : &look, aiming ? &look : &aim);
        mouse_read(aiming ? &aim : &look, &m, ms += 16, &x, &y);
        all += x;
    }
    assert(all == m.dx - before && all == 900);

    /* The picture tips up by 2.8 degrees after aiming: the view stays, and a second time as well */
    MouseTilt tilt = {0};
    float down = 0.3f;
    for (int turn = 1; turn <= 2; turn++) {
        const float from = down;
        for (int i = 0; i <= 90; i++) {
            const float tipped = 0.0487f * (i < 60 ? i / 60.0f : 1.0f);   /* only its first and its last step come as a surprise */
            const float seen = down - tipped;                /* where the picture looked, a frame ago */
            down += mouse_tilt(&tilt, turn, down - seen, 0.15f / 60);
            assert(fabsf(down - tipped - from) < 0.0009f);
        }
        assert(fabsf(down - 0.0487f - from) < 1e-5f);
        down = from;
    }
    assert(mouse_tilt(&tilt, 2, 1.0f, 0.0025f) == 0.0025f && mouse_tilt(&tilt, 3, 9.0f, 0.0025f) == 0);   /* a jump of the picture is not that */

    /* The same movement turns the view by the same angle at every frame rate and at every speed of the hand */
    const int fps[] = { 20, 30, 60, 120, 144, 360, 1000 }, speed[] = { 60, 1000, 40000 };
    for (unsigned s = 0; s < sizeof speed / sizeof *speed; s++)
        for (unsigned i = 0; i < sizeof fps / sizeof *fps; i++) {
            float yaw = 3.0f;
            double turned = 0;
            long sent = 0;
            for (int j = 1; j <= fps[i]; j++) {
                const long now = (long)((double)speed[s] * j / fps[i]);
                mouse_add(&m, now - sent, 0);
                sent = now;
                mouse_read(&look, &m, ms += 1000.0 / fps[i], &x, &y);
                const float was = yaw, d = mouse_radians(x, MOUSE_LOOK_DEG, 100);
                yaw = mouse_wrap(yaw + d);
                assert(yaw >= -3.1416f && yaw <= 3.1416f);
                assert(fabsf(mouse_wrap(yaw - was - d)) < 1e-3f);
                turned += d;
            }
            assert(fabs(turned * 57.29578 - speed[s] * MOUSE_LOOK_DEG) < speed[s] * 1e-5 + 1e-3);
        }
    assert(fabsf(mouse_radians(10, 0.1f, 250) - 2.5f * mouse_radians(10, 0.1f, 100)) < 1e-6f);
    assert(fabsf(mouse_wrap(40.0f) - (40.0f - 6 * 6.28318531f)) < 1e-4f);

    assert(mouse_clamp(0.5f, 0.1f, -1, 1) == 0.6f && mouse_clamp(0.9f, 5, -1, 1) == 1 && mouse_clamp(0, -5, -1, 1) == -1);
    assert(mouse_clamp(1.5f, 0.2f, -1, 1) == 1.5f && mouse_clamp(1.5f, -0.2f, -1, 1) == 1.3f);   /* outside: only back */
    assert(mouse_limit(3, 1) == 1 && mouse_limit(-3, 1) == -1 && mouse_limit(0.5f, 1) == 0.5f && mouse_limit(3, 0) == 0);

    for (unsigned i = 0; i < sizeof MOUSE_OLD_AIM / sizeof *MOUSE_OLD_AIM; i++) {
        const double old = 112.6 / MOUSE_OLD_AIM[i][0], now = MOUSE_AIM_DEG * 0.75 * MOUSE_OLD_AIM[i][1] * 0.01;   /* degrees a count, as measured */
        assert(MOUSE_OLD_AIM[i][0] == 650 || (now / old > 0.9 && now / old < 1.1));
    }
    return 0;
}
