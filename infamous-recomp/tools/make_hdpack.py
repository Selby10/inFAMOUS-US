"""make_hdpack.py -- texture packs with larger pictures for the port (ps3recomp/libs/video/rsx_hdpack.h). Needs Pillow 11.2 or newer.

  make_hdpack.py extract <folder or .xpp> <pictures folder>
      writes every different picture of the packs once, as PNG, upright:  <checksum>_<hash>_<w>x<h>_DXT<n>.png
  make_hdpack.py pack <upscaled pictures folder> <mods folder>/<Mod>/textures.hdp [--max 4096] [--times 4] [--like <pictures folder>]
      reads PNGs of those names in any larger size (2x, 4x ...), adds the smaller levels, compresses, writes the pack.
      --times: at most so many times the original's size.
      --like (needs numpy): the folder "extract" wrote. Brightness and colour are taken from there, only the detail from the upscaled
      picture (upscalers darken); what an upscaler spoiled altogether is replaced by the original, plainly enlarged.

Between the two, any upscaler can work on the folder, as long as the file names stay (anything after DXT<n> is ignored).
Keep the extracted pictures to yourself: they are the game's."""
import io, os, re, struct, sys
from concurrent.futures import ProcessPoolExecutor
from PIL import Image

FMT = {0x86: (1, 8, b'DXT1'), 0x87: (3, 16, b'DXT3'), 0x88: (5, 16, b'DXT5')}
TAIL = bytes([0x00, 0x03, 0x01, 0x01, 0x80, 0x07, 0x80, 0x00, 0x00, 0x00, 0xAA, 0xE4])   # end of a picture's 48-byte record
NAME = re.compile(r'([0-9a-f]{8})_([0-9a-f]{16})_(\d+)x(\d+)_DXT([135])', re.I)


def nbytes(w, h, f): return ((w + 3) // 4) * ((h + 3) // 4) * FMT[f][1]


def csum(d):   # tex_csum of rsx_d3d12_backend.c
    n = len(d); step = n // 1024 if n > 4096 else 4; h = 2166136261
    for i in range(0, n - 3, step): h = ((h ^ int.from_bytes(d[i:i + 4], 'little')) * 16777619) & 0xFFFFFFFF
    return h


def fnv(d):    # kg_fnv
    h = 0xCBF29CE484222325
    for (v,) in struct.iter_unpack('<Q', d[:len(d) & ~7]): h = ((h ^ v) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def catalog(d):   # pm_catalog of rsx_picmods.h
    if len(d) < 0x40: return
    base = struct.unpack_from('>I', d, 0x28)[0]; seen = set(); k = d.find(TAIL, 0x24)
    while k >= 0:
        if not k & 3:
            off, w, h, f = struct.unpack_from('>I', d, k - 8)[0], *struct.unpack_from('>II', d, k - 0x24), d[k - 2]
            if f in FMT and 0 < w <= 4096 and 0 < h <= 4096 and off not in seen and base + off + nbytes(w, h, f) <= len(d):
                seen.add(off); yield w, h, f, d[base + off:base + off + nbytes(w, h, f)]
        k = d.find(TAIL, k + 1)


def dds(w, h, f, data):
    return struct.pack('<4s7I44x2I4s5I5I', b'DDS ', 124, 0x1007, h, w, 0, 0, 0, 32, 4, FMT[f][2], 0, 0, 0, 0, 0, 0x1000, 0, 0, 0, 0) + data


def decode(w, h, f, data): return Image.open(io.BytesIO(dds(w, h, f, data))).convert('RGBA').transpose(Image.Transpose.FLIP_TOP_BOTTOM)


def packs(p):
    if os.path.isfile(p): yield p; return
    for r, _, fs in os.walk(p):
        for x in sorted(fs):
            if x.lower().endswith('.xpp'): yield os.path.join(r, x)


def extract(src, out, least=16):
    os.makedirs(out, exist_ok=True); seen = set(); n = 0
    for p in packs(src):
        for w, h, f, d in catalog(open(p, 'rb').read()):
            n += 1
            if min(w, h) < least or (w | h) & 3: continue
            key = (w, h, f, hash(d))
            if key in seen: continue
            seen.add(key); decode(w, h, f, d).save(os.path.join(out, '%08x_%016x_%dx%d_DXT%d.png' % (csum(d), fnv(d), w, h, FMT[f][0])))
    print('%d pictures, %d different ones written to %s' % (n, len(seen), out))


def premul_half(im):   # half size; colours weighted by alpha, so hidden colours do not bleed into edges
    w, h = im.size; s = (max(1, w // 2), max(1, h // 2))
    if im.getextrema()[3][0] == 255: return im.resize(s, Image.Resampling.BOX)
    small = im.resize(s, Image.Resampling.BOX); pm = im.convert('RGBa').resize(s, Image.Resampling.BOX).convert('RGBA')
    a = small.getchannel('A'); pm.putalpha(a); return Image.composite(pm, small, a.point(lambda v: 255 if v > 7 else 0))


def blur(a, r):   # Gaussian; the edges wrap, like the game's tiles
    import numpy as np
    n = int(3 * r + 0.5); k = np.exp(-0.5 * (np.arange(-n, n + 1) / r) ** 2); k /= k.sum()
    for ax in (0, 1):
        f = np.zeros(a.shape[ax])
        for i, w in zip(range(-n, n + 1), k): f[i % a.shape[ax]] += w
        a = np.real(np.fft.ifft(np.fft.fft(a, axis=ax) * np.fft.fft(f).reshape((-1, 1, 1) if ax == 0 else (1, -1, 1)), axis=ax))
    return a


def match(im, orig):   # returns the picture with the original's brightness and colour, and whether it was spoiled
    import numpy as np
    big = orig.resize(im.size, Image.Resampling.LANCZOS)
    u, o = np.asarray(im, np.float32), np.asarray(big, np.float32); r = max(2, min(im.size) // 128); k = max(1, r // 2)   # what is left after that blur is the same at a k-th of the size
    wt = o[..., 3:] / 255 + 0.02; oc = o[..., :3]   # see-through places hardly count: their hidden colour (often black) must not darken hair, leaves and decals
    if orig.getextrema()[3][0] < 255:
        q = np.asarray(orig, np.float32); qw = q[..., 3:] / 255 + 0.02; up = lambda c: np.asarray(Image.fromarray(c).resize(im.size, Image.Resampling.BICUBIC))
        d = np.maximum(up(qw[..., 0]), 0.01); oc = np.clip(np.dstack([up(q[..., c] * qw[..., 0]) / d for c in range(3)]), 0, 255)
    small = lambda a: a.reshape(a.shape[0] // k, k, a.shape[1] // k, k, a.shape[2]).mean((1, 3))
    off = blur(small((oc - u[..., :3]) * wt), r / k) / np.maximum(blur(small(wt), r / k), 1e-3); seen = o[..., 3] > 8
    if k > 1:   # back to size, one pixel of the other side around it so that the edges still meet
        q = np.pad(off, ((2, 2), (2, 2), (0, 0)), 'wrap').astype(np.float32)
        off = np.dstack([np.asarray(Image.fromarray(q[..., c]).resize((q.shape[1] * k, q.shape[0] * k), Image.Resampling.BICUBIC)) for c in range(3)])[2 * k:-2 * k, 2 * k:-2 * k]
    if min(orig.size) < 64 or (seen.any() and np.sqrt((off[seen] ** 2).mean()) > 32): return big, True
    return Image.fromarray(np.dstack([np.clip(u[..., :3] + off, 0, 255), u[..., 3]]).round().astype(np.uint8)), False


def encode(job):
    path, m, most, like, times = job; cs, fn, w, h, t = int(m[1], 16), int(m[2], 16), int(m[3]), int(m[4]), int(m[5]); f = {1: 0x86, 3: 0x87, 5: 0x88}[t]
    im = Image.open(path).convert('RGBA')
    if im.width * h != im.height * w or im.width < w: return None, '%s: %dx%d is not a larger %dx%d' % (os.path.basename(path), *im.size, w, h)
    if like and os.path.basename(os.path.dirname(path)) != 'redone':   # a redone one is used as it is: matching would bring back a blurred trace of what was there
        o = os.path.join(like, m[0] + '.png')
        if os.path.exists(o):
            im, bad = match(im, Image.open(o).convert('RGBA'))
            if bad and min(w, h) >= 64: print('spoiled by the upscaler, the original is used:', m[0])
    while (max(im.size) > most or im.width > times * w) and im.width >= 2 * w: im = premul_half(im)
    W, H = im.size
    if (W | H) & 3: return None, '%s: %dx%d is not a multiple of 4' % (os.path.basename(path), W, H)
    im = im.transpose(Image.Transpose.FLIP_TOP_BOTTOM); lev = []
    while True:
        b = io.BytesIO(); x = im
        if t == 1: a = x.getchannel('A').point(lambda v: 255 if v > 127 else 0); x = x.copy(); x.putalpha(a)
        x.save(b, 'DDS', pixel_format=FMT[f][2].decode()); d = b.getvalue()[128:]
        assert len(d) == nbytes(*im.size, f), (path, im.size, len(d)); lev.append(d)
        if min(im.size) < 8 or len(lev) == 13: break
        im = premul_half(im)
    return (cs, w, h, f, W, H, len(lev), fn, b''.join(lev)), None


def pack(src, out, most, like=None, times=64, only=None, pick=None):   # only: these names; pick: name -> the file to use instead of the one in src
    where = {x: os.path.join(r, x) for r, _, fs in os.walk(src) for x in fs if x.lower().endswith('.png')} | (pick or {}); where = {x: f for x, f in where.items() if only is None or x in only}
    jobs = [(where[x], m, most) for x in sorted(where) if (m := NAME.match(x))]
    if not jobs: sys.exit('No pictures with the names of "extract" in ' + src)
    jobs = [(p, (m[0], *m.groups()), k, like, times) for p, m, k in jobs]; ents = []; at = (64 + 64 * len(jobs) + 4095) & ~4095
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True); tmp = out + '.part'
    with open(tmp, 'wb') as o, ProcessPoolExecutor(min(os.cpu_count() or 4, 10)) as ex:
        for i, (e, err) in enumerate(ex.map(encode, jobs, chunksize=4)):
            if err: print('left out:', err); continue
            o.seek(at); o.write(e[8]); ents.append(struct.pack('<8I4Q', *e[:7], 0, e[7], at, len(e[8]), 0)); at = (at + len(e[8]) + 4095) & ~4095
            if i % 250 == 249: print('%d of %d' % (i + 1, len(jobs)), flush=True)
        o.seek(0); o.write(struct.pack('<8sII48x', b'INFHDTX1', 1, len(ents)) + b''.join(ents))
    os.replace(tmp, out); print('%s: %d pictures, %.0f MB' % (out, len(ents), os.path.getsize(out) / 2**20))


if __name__ == '__main__':
    a = sys.argv[1:]; most = 4096; like = None; times = 64
    if '--like' in a: i = a.index('--like'); like = a[i + 1]; del a[i:i + 2]
    if '--times' in a: i = a.index('--times'); times = int(a[i + 1]); del a[i:i + 2]
    if '--max' in a: i = a.index('--max'); most = int(a[i + 1]); del a[i:i + 2]
    if len(a) != 3 or a[0] not in ('extract', 'pack'): sys.exit(__doc__)
    extract(a[1], a[2]) if a[0] == 'extract' else pack(a[1], a[2], most, like, times)
