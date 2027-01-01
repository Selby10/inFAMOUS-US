"""Hook the mouse into the game's two cameras, in a build copy (the lift itself is checked byte for byte by the installer).

ps3recomp/libs/input/cellPad.c has the other side: ps3_pad_mouse_*, "MOUSE LOOK". Labels and addresses differ between the versions of the
game, so everything is found by what the code around it does, and it is an error when something is not there exactly once."""
from pathlib import Path
import re
import sys

DECL = 'extern "C" void ps3_pad_rstick_read('
OURS = '''extern "C" void ps3_pad_mouse_camera(uint32_t ctrl, uint32_t out_x, uint32_t out_y, int aim);
extern "C" int ps3_pad_mouse_orbit(uint32_t cam, uint32_t ctrl);
extern "C" void ps3_pad_mouse_orbit_turn(uint32_t cam, float* angles);
extern "C" int ps3_pad_mouse_free(void);
extern "C" void ps3_pad_mouse_orbit_distance(uint32_t cam, float* place, int cut);
extern "C" int ps3_pad_mouse_aim(uint32_t cam, uint32_t limits, double zoom);
'''
CALL = r'        ctx->lr = 0x[0-9A-F]+; func_[0-9A-F]+\(ctx\);(?: DRAIN_TRAMPOLINE\(ctx\);)?'


def function_at(source, pos):
    """The bounds of the function that holds pos."""
    start = source.rfind('\nvoid func_', 0, pos) + 1
    end = source.find('\n}\n', pos)
    if not start or end < 0:
        raise ValueError('The camera code is not inside a function')
    return start, end + 3


def once(what, pattern, repl, text):
    text, count = re.subn(pattern, repl, text)
    if count != 1:
        raise ValueError(f'Expected {what} once, found {count}')
    return text


def reads(source):
    """Both cameras' own look at the right stick. Save r3 (the controller), r4 and r5 before the getter can clobber
    them, keep its other outputs and side effects, then replace only the two numbers the camera uses."""
    if source.count(DECL) != 1 or 'ps3_pad_mouse_camera(' in source:
        raise ValueError('Expected the original camera hooks in ppu_recomp_000.cpp')
    source = source.replace(DECL, OURS + DECL)
    for site, aim in (('73FEC', 0), ('856F0', 1)):
        source = once(f'a camera read at {site}', rf'(        ps3_pad_rstick_read\(0x{site}u,.*\n)({CALL})',
            r'\1' + '        { const uint32_t mouse_ctrl = (uint32_t)ctx->gpr[3];\n'
            '        const uint32_t mouse_x = ctx->gpr[4] ? (uint32_t)ctx->gpr[5] : 0;\n'
            '        const uint32_t mouse_y = ctx->gpr[4] ? (uint32_t)ctx->gpr[6] : 0;\n'
            r'\2' + f'\n        if (mouse_x && mouse_y) ps3_pad_mouse_camera(mouse_ctrl, mouse_x, mouse_y, {aim}); }}', source)
    return source


def orbit(f):
    """Third-person camera. Where it asks for the stick's push (+0x18): the mouse steers as well. Where the new angles are ready
    (speed * time + angles, just before they are wrapped): the mouse's turn on top."""
    f = once('the question whether the stick is pushed',
        r'(        \{ uint32_t tmp = vm_read32\(ctx->gpr\[24\] \+ 0x18\);[^\n]*\n'
        r'        \{ double a = ctx->fpr\[0\]; double b = ctx->fpr\[31\];[^\n]*\n'
        r'        ctx->gpr\[26\] = vm_read32\(ctx->gpr\[1\] \+ 0x730\);\n)'
        r'        if \(\(!\(\(ctx->cr >> 0\) & 4\)\)\) goto (loc_[0-9A-F]+);\n',
        r'\1        { const int mouse = ps3_pad_mouse_orbit((uint32_t)ctx->gpr[27], (uint32_t)ctx->gpr[24]);\n'
        r'        if (!mouse && (!((ctx->cr >> 0) & 4))) goto \2; }\n', f)
    return once('the new angles',
        r'(        \{ float a\[4\],b\[4\],c\[4\],d\[4\]; ppu_vldf4\(&ctx->vr\[26\],a\); ppu_vldf4\(&ctx->vr\[27\],b\); ppu_vldf4\(&ctx->vr\[2\],c\);[^\n]*ppu_vstf4\(&ctx->vr\[2\],d\); \}\n)'
        rf'({CALL}\n)',
        r'\1        { float angles[4]; ppu_vldf4(&ctx->vr[2], angles); ps3_pad_mouse_orbit_turn((uint32_t)ctx->gpr[27], angles); ppu_vstf4(&ctx->vr[2], angles); }\n\2', f)


def place(source):
    """The function that moves the third-person camera to its new place. It goes straight there after a cut (flag in r24), otherwise
    no faster than a limit. The mouse goes straight there too."""
    hits = []
    for m in re.finditer(r'(?:rc_g|ctx->gpr\[)0\]? = \(uint64_t\)ppc_rlwinm\(\(uint32_t\)(?:rc_g|ctx->gpr\[)24\]?, 0, 24, 31\);\n'
                         r'        \{ int64_t a = \(int32_t\)(?:rc_g|ctx->gpr\[)0\]?; int64_t b = \(int64_t\)0;[^\n]*\n'
                         r'        if \((\(!\(\((?:rc_|ctx->)cr >> 0\) & 2\)\))\) goto (loc_[0-9A-F]+);\n', source):
        start, end = function_at(source, m.start())
        body = source[start:end]
        # the cut flag of the camera's object, the two counters of its wall check and its place in the frame before
        if all(re.search(rf'\+ {x}\)', body) for x in ('0x930', '0x298', '0x29C', '0x1B0')):
            hits.append(m)
    if len(hits) != 1:
        raise ValueError(f'Expected the camera\'s move to its new place once, found {len(hits)}')
    m = hits[0]
    line = f'        if (ps3_pad_mouse_free() || {m[1]}) goto {m[2]};\n'
    source = source[:m.start(1)].rsplit('\n', 1)[0] + '\n' + line + source[m.end():]
    # there: the first call turns the place into yaw, pitch and distance, in v2
    start, end = function_at(source, m.start())
    r = 'rc_g{}' if 'rc_g24' in m[0] else 'ctx->gpr[{}]'
    distance = ('        { float place[4]; ppu_vldf4(&ctx->vr[2], place); ps3_pad_mouse_orbit_distance((uint32_t)' + r.format(28) +
                ', place, (' + r.format(24) + ' & 0xFF) != 0); ppu_vstf4(&ctx->vr[2], place); }\n')
    body = once('the new place as angles and distance',
        rf'(\n{m[2]}:\n(?:(?!        ctx->lr = |loc_)[^\n]*\n)*        ctx->lr = 0x[0-9A-F]+; [^\n]*func_[0-9A-F]+\(ctx\);[^\n]*\n)',
        lambda x: x[1] + distance, source[start:end])
    return source[:start] + body + source[end:]


def aim(f):
    """Aiming camera: what the right stick (r23 = 1) does when its job is to turn the view."""
    m = re.search(r'\n(loc_[0-9A-F]+):\n(        \{ uint32_t tmp = vm_read32\(ctx->gpr\[30\] \+ -0x7F18\);[^\n]*\n'
                  r'        \{ double a = ctx->fpr\[25\]; double b = ctx->fpr\[0\];[^\n]*\n'
                  r'        if \(\(\(ctx->cr >> 0\) & 8\)\) goto (loc_[0-9A-F]+);\n'
                  r'        \{ int64_t a = \(int32_t\)ctx->gpr\[10\]; int64_t b = \(int64_t\)1;[^\n]*\n)', f)   # the kind: 0 or 1
    if not m or f.count(m[2]) != 1 or f'goto {m[1]};' not in f:
        raise ValueError('Expected the aiming camera\'s turn once')
    line = ('        if ((uint32_t)ctx->gpr[23] == 1u && ps3_pad_mouse_aim((uint32_t)ctx->gpr[31], (uint32_t)ctx->gpr[26] + 0x140, ctx->fpr[26])) '
            f'goto {m[3]};\n')
    return f[:m.start(2)] + line + f[m.start(2):]


def hook(source):
    source = reads(source)
    for site, change in (('0x73FECu', orbit), ('0x856F0u', aim)):
        start, end = function_at(source, source.index(f'ps3_pad_rstick_read({site},'))
        source = source[:start] + change(source[start:end]) + source[end:]
    return place(source)


if __name__ == '__main__':
    src, dst = map(Path, sys.argv[1:])
    dst.write_text(hook(src.read_text(encoding='latin1')), encoding='latin1')
