/* mouse_window.h -- when mouse look may take the pointer, and when the pointer is hidden (cellPad.c, Windows only).
 *
 * Issue 39: while the mouse is on the window's frame, or the window is being moved or resized, the pointer belongs to Windows. Leaving
 * the inside of the window is no reason to let go once mouse look has it: a fast flick in a small window does that between two polls.
 * Issue 41: with a controller in use the pointer is not taken, so it stays where the player left it. Before, every cutscene and the map
 * let go of it and then moved it to the middle again. It is hidden while the controller is in use and comes back when the mouse moves. */
#pragma once
typedef struct { int in_client, on_frame, modal, button, captured; } MouseWhere;
/* 1 = Windows needs the pointer now */
static int mouse_is_windows(const MouseWhere* m)
{
    if (m->modal) return 1;
    if (m->captured || m->in_client) return 0;
    return m->on_frame || m->button;
}
/* 1 = mouse look may take a pointer it does not have. kbm: 1 keyboard/mouse in use, 0 controller, -1 not known yet */
static int mouse_may_take(int controller, int kbm, unsigned long long since_kbm_ms)
{
    return !controller || kbm != 0 || since_kbm_ms < 500;
}
