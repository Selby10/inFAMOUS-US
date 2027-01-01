/* Standalone regression test of who owns the mouse pointer: cc tests/mouse_window.c -o mouse_window_test (tools/tests/test_mouse_look.py) */
#undef NDEBUG
#include "../../ps3recomp/libs/input/mouse_window.h"
#include <assert.h>

int main(void)
{
    MouseWhere in = { .in_client = 1 }, frame = { .on_frame = 1 }, out = {0};
    assert(!mouse_is_windows(&in));
    assert(mouse_is_windows(&frame));                       /* issue 39: about to drag or resize the window */
    assert(!mouse_is_windows(&out));                        /* elsewhere on the screen, no button */
    out.button = 1; assert(mouse_is_windows(&out));
    in.button = 1; assert(!mouse_is_windows(&in));          /* a shot, not a drag */
    frame.captured = 1; assert(!mouse_is_windows(&frame));  /* a fast flick across the frame does not let go */
    in.modal = in.captured = 1; assert(mouse_is_windows(&in));   /* moved, resized or its menu open: always Windows' */

    assert(mouse_may_take(0, 0, 100000) && mouse_may_take(0, -1, 100000));   /* no controller */
    assert(mouse_may_take(1, 1, 100000) && mouse_may_take(1, -1, 100000));
    assert(!mouse_may_take(1, 0, 100000));                  /* issue 41: playing with a controller */
    assert(mouse_may_take(1, 0, 100));                      /* the hand has just gone to the mouse */
    return 0;
}
