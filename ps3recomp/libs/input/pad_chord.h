/* Controller shortcuts: hold View (Select, Share, Create, Minus) and press Y / X / B (Triangle / Square / Circle) for the settings, the
 * cheats and the frame rate. Included by cellPad.c; the menus take the result (rsx_ui_overlay.c chord_take).
 *
 * The game has its own use for Select, so it does not see the button while it is held: let go without a combination, the press is handed
 * on then, long enough for a slow frame. A face button of a combination stays hidden until it is let go. */
enum { PAD_CH_MENU = 1, PAD_CH_CHEATS = 2, PAD_CH_FPS = 4, PAD_CH_TAP = 8 };   /* bits of g_pad_chord; TAP = Select alone, closes a menu */
#define PAD_CH_FACES (CELL_PAD_CTRL_TRIANGLE | CELL_PAD_CTRL_SQUARE | CELL_PAD_CTRL_CIRCLE)
#define PAD_CH_PULSE 80u   /* ms */
typedef struct { u16 prev, eat; int held, used; unsigned long long pulse; } PadChord;

/* b = the buttons of one controller; returns what the game gets, *req = PAD_CH_* bits that just happened */
static u16 pad_chord_step(PadChord* c, u16 b, unsigned long long now, int* req)
{
    const u16 down = (u16)(b & ~c->prev); c->prev = b;
    c->eat &= b;                                                        /* let go: visible again from the next press on */
    if (b & CELL_PAD_CTRL_SELECT) {
        if (!c->held) { c->held = 1; c->used = 0; c->pulse = 0; }
        const u16 f = down & PAD_CH_FACES;
        if (f && !(down & CELL_PAD_CTRL_SELECT)) {
            *req |= (f & CELL_PAD_CTRL_TRIANGLE) ? PAD_CH_MENU : (f & CELL_PAD_CTRL_SQUARE) ? PAD_CH_CHEATS : PAD_CH_FPS;
            c->eat |= f; c->used = 1;
        }
    } else if (c->held) {
        c->held = 0;
        if (!c->used) { *req |= PAD_CH_TAP; c->pulse = now + PAD_CH_PULSE; }
    }
    b &= (u16)~(CELL_PAD_CTRL_SELECT | c->eat);
    if (now < c->pulse) b |= CELL_PAD_CTRL_SELECT;
    return b;
}
