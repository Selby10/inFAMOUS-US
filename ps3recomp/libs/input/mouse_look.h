/* mouse_look.h -- what a mouse movement means for the camera (cellPad.c, tools/mouse_camera.py).
 *
 * The mouse is not a stick. A stick gives a turning SPEED, so the game multiplies it by the frame's length, lets it build up, and
 * holds it below a maximum. A mouse gives a DISTANCE: so many counts, so many degrees, whatever the frame rate and however fast the
 * hand was. So nothing here knows about time, except that old movement is thrown away. */
#pragma once
#include <math.h>

/* degrees for one count at 100 %. At 800 DPI a full turn is 11 cm of desk, 14 cm while aiming. The game turns more slowly the closer it
 * zooms in, and its ordinary view while aiming has 0.75 for that. */
#define MOUSE_LOOK_DEG 0.10f
#define MOUSE_AIM_DEG  (0.08f / 0.75f)

/* "Aim Mouse Speed" up to version 1.6.0 (PAD_MOUSE_AIM_SPEED: counts a second for a full stick) as the per cent that turn the view as far.
 * 650 was the default and is in the settings file of everyone who ever saved it: that one becomes today's default. Looking around had no
 * speed that could be carried over (PAD_MOUSE_SPEED): how far a count went there depended on how fast it came. The launcher does the same. */
static const short MOUSE_OLD_AIM[][2] = { { 3600, 40 }, { 2800, 50 }, { 2200, 60 }, { 1600, 90 }, { 1200, 125 }, { 900, 150 }, { 650, 100 }, { 450, 300 }, { 325, 400 }, { 225, 600 }, { 150, 1000 } };

/* Everything the mouse has sent. The totals only grow, so any number of readers can each work out what is new to them. */
typedef struct MouseMotion {
    long dx, dy;
    unsigned part;        /* goes up when the mouse is taken or let go: what came before it is no one's business any more */
    int captured;
} MouseMotion;

typedef struct MouseReader {
    long dx, dy;
    unsigned part;
    double ms;
} MouseReader;

static inline void mouse_capture(MouseMotion* m, int captured)
{
    if (m->captured != captured) m->part++;
    m->captured = captured;
}

static inline void mouse_add(MouseMotion* m, long dx, long dy)
{
    if (!m->captured) return;
    m->dx += dx;
    m->dy += dy;
}

/* What is new since this reader's last call. A camera that was not looked through for a while (a cutscene, the other camera)
 * starts at zero: what the hand did meanwhile must not turn it all at once. */
#define MOUSE_STALE_MS 250.0
static inline int mouse_read(MouseReader* r, const MouseMotion* m, double ms, long* dx, long* dy)
{
    const int on = m->captured && r->part == m->part && ms - r->ms < MOUSE_STALE_MS;
    *dx = on ? m->dx - r->dx : 0;
    *dy = on ? m->dy - r->dy : 0;
    r->dx = m->dx;
    r->dy = m->dy;
    r->part = m->part;
    r->ms = ms;
    return *dx || *dy;
}

/* The game has two cameras, one of them for aiming, and only one of them turns the view. The one that takes over goes on where the other
 * stopped: what turned the view while aiming must not turn it once more after that, and nothing in between is lost. */
static inline void mouse_take_over(MouseReader* r, const MouseReader* other)
{
    if (other->ms > r->ms) *r = *other;
}

static inline float mouse_radians(long counts, float deg, float percent) { return (float)counts * deg * percent * (0.01f * 0.017453293f); }

static inline float mouse_wrap(float a)
{
    if (a > 3.14159265f) a -= 6.28318531f;
    else if (a < -3.14159265f) a += 6.28318531f;
    return a >= -3.1416f && a <= 3.1416f ? a : remainderf(a, 6.28318531f);
}

/* v moved by d, kept between lo and hi. Where it is already outside (the limits moved), it is not pulled back in. */
static inline float mouse_clamp(float v, float d, float lo, float hi)
{
    if (v < lo) lo = v;
    if (v > hi) hi = v;
    v += d;
    return v < lo ? lo : v > hi ? hi : v;
}

static inline float mouse_limit(float d, float most) { return d > most ? most : d < -most ? -most : d; }

/* After aiming, the game tips the picture against the angles its camera turns by: 2.8 degrees up, in a second and a half. With every
 * tap on the aim button the view would have climbed. tilt: how far it was tipped in the last picture; the next one goes on as fast.
 * Returns what that is more than before, for the camera to look down by, at most so much. since: which aiming this is about. */
typedef struct MouseTilt { double since; float was, next; } MouseTilt;
static inline float mouse_tilt(MouseTilt* t, double since, float tilt, float most)
{
    const int first = t->since != since;
    const float next = first ? tilt : tilt + mouse_limit(tilt - t->was, most), more = first ? 0.0f : next - t->next;
    t->since = since;
    t->was = tilt;
    t->next = next;
    return mouse_limit(more, most);
}
