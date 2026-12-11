"""Rebuild a shadowed texture out of evenly lit pixels taken from others drawn in the same style.

    py -3.14 tools/textures/relight_from.py shadowed.png --source lit1.png [--source lit2.png] --out flat.png

For every pixel of the shadowed texture, the patch around it (--patch) is compared with every
patch of the sources by its shape alone: each patch's brightness is made to average 0 and
spread 1 before comparing, so a brick in shadow still matches the same brick lit. The pixel is
then taken from the best patches: each nearby pixel's best match says what this pixel should
be (its own place moved by the same amount), and the colour most of them agree on wins, so the
bricks come over whole instead of pixel by pixel.

Only the evenly lit parts of the sources are used: patches darker than --lit times the
brightest patches' brightness are left out (the archways' shadows), or paint what to leave out
of a source in a copy of it (--exclude lit1_marked.png, any strong colour). Pixels that match
nothing well (--keep-below, a match from -1 to 1) stay as they are, and so do solid dark
areas of one colour at least --dark-block pixels square (windows and doors: wider than any mortar line), and
whatever is painted over in --keep (a copy of the texture, any strong colour).
See-through pixels stay see-through, and only match see-through.
"""

import argparse

import numpy as np
from PIL import Image

LUMA = np.array([0.299, 0.587, 0.114], np.float32)


def load(path):
    return np.asarray(Image.open(path).convert("RGBA")).astype(np.float32)


def patches(img, r):
    """Every (2r+1)^2 patch, edges repeated: (h*w, k*k) brightness and see-through."""
    h, w = img.shape[:2]
    lum = img[..., :3] @ LUMA
    alpha = (img[..., 3] > 0).astype(np.float32)
    pl = np.pad(lum, r, mode="edge")
    pa = np.pad(alpha, r, mode="edge")
    k = 2 * r + 1
    L = np.empty((h, w, k * k), np.float32)
    A = np.empty((h, w, k * k), np.float32)
    for dy in range(k):
        for dx in range(k):
            L[..., dy * k + dx] = pl[dy:dy + h, dx:dx + w]
            A[..., dy * k + dx] = pa[dy:dy + h, dx:dx + w]
    return L.reshape(h * w, -1), A.reshape(h * w, -1)


def describe(L, A):
    """Shape only: the opaque pixels' brightness at mean 0 and spread 1; see-through as its own part."""
    n = np.maximum(A.sum(1, keepdims=True), 1)
    mean = (L * A).sum(1, keepdims=True) / n
    d = (L - mean) * A
    sd = np.sqrt((d * d).sum(1, keepdims=True) / n)
    d = d / np.maximum(sd, 4.0)
    # see-through pixels: must line up (weighted strongly)
    return np.concatenate([d, (A - 0.5) * 6.0], 1), mean[:, 0]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("texture")
    ap.add_argument("--source", action="append", required=True)
    ap.add_argument("--exclude", action="append", default=[], help="a copy of a source (same order) with what to leave out painted over")
    ap.add_argument("--out", required=True)
    ap.add_argument("--patch", type=int, default=3, help="patch radius (3 = 7x7)")
    ap.add_argument("--vote", type=int, default=2, help="radius of the neighbours whose matches vote")
    ap.add_argument("--lit", type=float, default=0.85)
    ap.add_argument("--keep-below", type=float, default=0.3)
    ap.add_argument("--dark-block", type=int, default=4)
    ap.add_argument("--keep", help="a copy of the texture with what to leave as it is painted over")
    ap.add_argument("--compare")
    args = ap.parse_args()
    r = args.patch

    tgt = load(args.texture)
    h, w = tgt.shape[:2]
    TL, TA = patches(tgt, r)
    T, _ = describe(TL, TA)

    S_desc, S_pix, S_xy = [], [], []
    for si, path in enumerate(args.source):
        src = load(path)
        sh, sw = src.shape[:2]
        L, A = patches(src, r)
        D, mean = describe(L, A)
        opaque_mean = mean[A[:, (2 * r + 1) ** 2 // 2] > 0]
        bright = np.percentile(opaque_mean, 90)
        ok = mean >= args.lit * bright
        ok |= A[:, (2 * r + 1) ** 2 // 2] == 0  # (see-through places: always usable)
        if si < len(args.exclude):
            ex = load(args.exclude[si])
            ok &= (np.abs(ex - src)[..., :3].max(-1) < 12).reshape(-1)
        ys, xs = np.divmod(np.arange(sh * sw), sw)
        S_desc.append(D[ok])
        S_xy.append(np.stack([np.full(ok.sum(), si), ys[ok], xs[ok]], 1))
        S_pix.append(src)
        print(f"{path}: {ok.sum()} of {sh * sw} patches usable")
    S = np.concatenate(S_desc)
    SXY = np.concatenate(S_xy)

    # best match for every target pixel (by squared distance, in chunks)
    s2 = (S * S).sum(1)
    best = np.empty(h * w, int)
    score = np.empty(h * w, np.float32)
    feat = T.shape[1]
    for a in range(0, h * w, 512):
        t = T[a:a + 512]
        d = s2[None, :] - 2 * t @ S.T
        i = d.argmin(1)
        best[a:a + 512] = i
        dist = d[np.arange(len(i)), i] + (t * t).sum(1)
        score[a:a + 512] = 1 - dist / (2 * feat)
    off = SXY[best]  # (source, y, x) per target pixel
    oy = off[:, 1].reshape(h, w) - np.arange(h)[:, None]
    ox = off[:, 2].reshape(h, w) - np.arange(w)[None, :]
    osrc = off[:, 0].reshape(h, w)
    score = score.reshape(h, w)

    keep = np.zeros((h, w), bool)
    if args.keep:
        keep |= np.abs(load(args.keep) - tgt)[..., :3].max(-1) >= 12
    b = args.dark_block
    if b > 0:
        lum = tgt[..., :3] @ LUMA
        opaque = tgt[..., 3] > 0
        dark = (lum < 0.35 * np.percentile(lum[opaque], 90)) & opaque
        for y in range(h - b + 1):
            for x in range(w - b + 1):
                blk = tgt[y:y + b, x:x + b, :3]
                if dark[y:y + b, x:x + b].all() and (blk == blk[0, 0]).all():
                    keep[y:y + b, x:x + b] = True
    print(f"{keep.sum()} pixels kept as they are")
    out = tgt.copy()
    v = args.vote
    for y in range(h):
        for x in range(w):
            if tgt[y, x, 3] == 0 or keep[y, x]:
                continue
            votes = {}
            for qy in range(max(0, y - v), min(h, y + v + 1)):
                for qx in range(max(0, x - v), min(w, x + v + 1)):
                    if score[qy, qx] < args.keep_below:
                        continue
                    s = S_pix[osrc[qy, qx]]
                    sy, sx = y + oy[qy, qx], x + ox[qy, qx]
                    if not (0 <= sy < s.shape[0] and 0 <= sx < s.shape[1]) or s[sy, sx, 3] == 0:
                        continue
                    c = tuple(s[sy, sx, :3].astype(int))
                    votes[c] = votes.get(c, 0) + score[qy, qx] * (2.0 if (qy, qx) == (y, x) else 1.0)
            if votes:
                out[y, x, :3] = max(votes, key=votes.get)
    res = np.clip(out, 0, 255).astype(np.uint8)
    Image.fromarray(res).save(args.out)
    kept = (score < args.keep_below) & (tgt[..., 3] > 0)
    print(f"wrote {args.out}; match {score[tgt[..., 3] > 0].mean():.2f} on average, {kept.sum()} pixels matched nothing well")

    if args.compare:
        k = max(1, 600 // h)
        pair = Image.new("RGBA", (w * 2 + 2, h), (255, 0, 255, 255))
        for j, im in enumerate((tgt.astype(np.uint8), res)):
            layer = Image.new("RGBA", (w, h), (255, 0, 255, 255))
            layer.alpha_composite(Image.fromarray(im))
            pair.paste(layer, (j * (w + 2), 0))
        pair.resize((pair.width * k, h * k), Image.NEAREST).save(args.compare)


if __name__ == "__main__":
    main()
