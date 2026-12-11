"""Take baked lighting out of a texture, so that it looks evenly lit all over.

    py -3.14 tools/textures/delight.py texture.png --mask marked.png --out flat.png

The mask is a copy of the texture with the areas painted over in see-through colour
(any paint program's highlighter): red over the part whose lighting is right (the
reference), green, blue, yellow, cyan or magenta over each band of shadow. Each band
has its brightness matched to the red area's, shade for shade (its darkest pixels
become the red area's darkest, its middle its middle, and so on), so mortar stays
mortar and only the lighting changes. A pixel the highlighter barely changed (dark
mortar) joins the band painted next to it.

Whatever has no colour in the mask (or everything, without a mask) is flattened by
its surroundings instead: each pixel is divided by the blurred brightness around it
(--radius) and scaled to the red area's, which evens out painted gradients and
soft shadows. --method rank instead gives each pixel the reference brightness for its
place among its neighbours (more even, but large blocks of stone lose their shading).

Only brightness changes: each pixel keeps its own colour, scaled. See-through pixels
are left alone. --compare writes the original and the result side by side, enlarged.
"""

import argparse
import sys

import numpy as np
from PIL import Image

LUMA = np.array([0.299, 0.587, 0.114])
# highlighter colours: the channels it raises
HUES = {"red": (1, 0, 0), "green": (0, 1, 0), "blue": (0, 0, 1), "yellow": (1, 1, 0), "cyan": (0, 1, 1), "magenta": (1, 0, 1)}


def labels_from_mask(tex, mask, threshold, reach):
    """-1 unmarked, 0 reference (red), 1.. the other highlighter colours."""
    d = mask[..., :3].astype(float) - tex[..., :3].astype(float)
    h, w = d.shape[:2]
    lab = np.full((h, w), -1, int)
    names = list(HUES)
    strength = np.full((h, w), threshold, float)
    for i, n in enumerate(names):
        on = np.array(HUES[n], bool)
        # raised in its channels, more than in the others
        score = d[..., on].min(-1) - (d[..., ~on].max(-1) if (~on).any() else 0)
        better = score > strength
        lab[better] = i
        strength[better] = score[better]
    opaque = tex[..., 3] > 0
    lab[~opaque] = -1
    # pixels the highlighter hardly changed (dark ones): the band around them
    for _ in range(reach):
        grow = lab.copy()
        todo = (lab < 0) & opaque
        if not todo.any():
            break
        votes = np.zeros((len(names), h, w), int)
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                s = np.full((h, w), -1, int)
                s[max(dy, 0):h + min(dy, 0), max(dx, 0):w + min(dx, 0)] = lab[max(-dy, 0):h + min(-dy, 0), max(-dx, 0):w + min(-dx, 0)]
                for i in range(len(names)):
                    votes[i] += s == i
        best = votes.argmax(0)
        has = votes.max(0) > 0
        grow[todo & has] = best[todo & has]
        lab = grow
    return lab, names


def quantiles(values):
    """Each value's place among them, 0..1 (ties share the middle of their places)."""
    n = len(values)
    if n == 1:
        return np.array([0.5])
    order = np.argsort(values, kind="stable")
    ranks = np.empty(n)
    ranks[order] = np.arange(n)
    # ties: the mean of their ranks
    uniq, inv = np.unique(values, return_inverse=True)
    sums = np.bincount(inv, ranks)
    counts = np.bincount(inv)
    return (sums / counts)[inv] / (n - 1)


def at_quantile(sorted_ref, q):
    return np.interp(q * (len(sorted_ref) - 1), np.arange(len(sorted_ref)), sorted_ref)


def box(a, wgt, r):
    """Sum over a (2r+1)^2 window of a*wgt and of wgt."""
    def sat(x):
        p = np.pad(x, ((r + 1, r), (r + 1, r)))
        c = p.cumsum(0).cumsum(1)
        k = 2 * r + 1
        return c[k:, k:] - c[:-k, k:] - c[k:, :-k] + c[:-k, :-k]
    return sat(a * wgt), sat(wgt)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("texture")
    ap.add_argument("--mask", help="the texture with the reference painted red and the shadow bands in other colours")
    ap.add_argument("--out", required=True)
    ap.add_argument("--radius", type=int, default=7, help="window for the unmarked areas (pixels each way)")
    ap.add_argument("--method", choices=["rank", "divide"], default="divide")
    ap.add_argument("--threshold", type=float, default=12, help="how much the highlighter must have raised a pixel")
    ap.add_argument("--reach", type=int, default=3, help="how far a band takes in the pixels the highlighter missed")
    ap.add_argument("--palette", action="store_true", help="bands take the red area's own colours (the one at the same shade) instead of their own colours brightened")
    ap.add_argument("--compare", help="also write original | result, enlarged")
    args = ap.parse_args()

    tex = np.asarray(Image.open(args.texture).convert("RGBA")).copy()
    h, w = tex.shape[:2]
    opaque = tex[..., 3] > 0
    rgb = tex[..., :3].astype(float)
    lum = rgb @ LUMA
    target = lum.copy()

    if args.mask:
        mask = np.asarray(Image.open(args.mask).convert("RGBA"))
        if mask.shape != tex.shape:
            sys.exit(f"the mask is {mask.shape[1]}x{mask.shape[0]}, the texture {w}x{h}")
        lab, names = labels_from_mask(tex, mask, args.threshold, args.reach)
    else:
        lab, names = np.full((h, w), -1, int), list(HUES)

    ref_sel = (lab == 0) & opaque
    if not ref_sel.any():
        # no reference painted: the whole texture
        ref_sel = opaque
        print("no red reference in the mask: matching to the whole texture's brightness")
    ref_order = np.argsort(lum[ref_sel], kind="stable")
    ref = lum[ref_sel][ref_order]
    ref_cols = rgb[ref_sel][ref_order]
    picked = {}

    for i, n in enumerate(names):
        sel = (lab == i) & opaque
        if i == 0 or not sel.any():
            continue
        q = quantiles(lum[sel])
        target[sel] = at_quantile(ref, q)
        if args.palette:
            picked[i] = (sel, ref_cols[np.rint(q * (len(ref) - 1)).astype(int)])
        print(f"{n}: {sel.sum()} pixels, mean brightness {lum[sel].mean():.0f} -> {target[sel].mean():.0f}")

    rest = (lab < 0) & opaque
    if rest.any():
        r = args.radius
        wgt = rest.astype(float)
        if args.method == "divide":
            s, c = box(lum, wgt, r)
            local = s / np.maximum(c, 1e-6)
            target[rest] = lum[rest] / np.maximum(local[rest], 1.0) * ref.mean()
        else:
            # where each pixel ranks among its unmarked neighbours
            below = np.zeros((h, w))
            same = np.zeros((h, w))
            count = np.zeros((h, w))
            ys, xs = np.nonzero(rest)
            for y, x in zip(ys, xs):
                y0, y1, x0, x1 = max(0, y - r), min(h, y + r + 1), max(0, x - r), min(w, x + r + 1)
                win = lum[y0:y1, x0:x1][rest[y0:y1, x0:x1]]
                below[y, x] = (win < lum[y, x]).sum()
                same[y, x] = (win == lum[y, x]).sum()
                count[y, x] = len(win)
            q = (below + (same - 1) / 2) / np.maximum(count - 1, 1)
            target[rest] = at_quantile(ref, q[rest])
        print(f"unmarked: {rest.sum()} pixels flattened by their surroundings ({args.method}, radius {r})")

    scale = np.where(lum > 0, target / np.maximum(lum, 1e-6), 0)
    out = rgb * scale[..., None]
    # a black pixel that should be lighter: grey at that brightness
    black = (lum <= 0) & (target > 0)
    out[black] = target[black, None]
    for sel, cols in picked.values():
        out[sel] = cols
    out = np.clip(np.rint(out), 0, 255)
    res = tex.copy()
    res[opaque, :3] = out[opaque].astype(np.uint8)
    Image.fromarray(res).save(args.out)
    print(f"wrote {args.out}")

    if args.compare:
        k = max(1, 600 // h)
        pair = Image.new("RGBA", (w * 2 + 2, h), (255, 0, 255, 255))
        for j, im in enumerate((tex, res)):
            layer = Image.new("RGBA", (w, h), (255, 0, 255, 255))
            layer.alpha_composite(Image.fromarray(im))
            pair.paste(layer, (j * (w + 2), 0))
        pair.resize((pair.width * k, h * k), Image.NEAREST).save(args.compare)


if __name__ == "__main__":
    main()
