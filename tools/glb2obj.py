"""A .glb (glTF binary) model as a Wavefront .obj for the textures folder's models (README:
"3D models in place of the track's objects"), in game units: stood on y = bottom, centred on
x and z, scaled to a height.

    py -3.14 tools/glb2obj.py model.glb OUT_DIR NAME_<key> --height 1788 --bottom -894
        [--prefix lamp3_] [--color Glass=255,255,255] [--fullbright Glass] [--edges Glass=0.15]

Each material becomes <prefix><material>.png in OUT_DIR: its base colour texture, or a small
picture of its base colour (--color sets it). --fullbright also writes <..>_fullbright.png
(drawn at full brightness, unlit). --edges gives a material without a texture of its own a
picture of its colour darkening towards its edges (by that much at the very edge), laid once
across each separate piece of it (each pane of a lamp's glass). Draco-compressed meshes need DracoPy (pip install DracoPy);
WebP pictures, Pillow.
"""
import argparse
import io
import json
import os
import struct

import numpy as np
from PIL import Image

COMPONENTS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}
TYPES = {5120: np.int8, 5121: np.uint8, 5122: np.int16, 5123: np.uint16, 5125: np.uint32, 5126: np.float32}


def piece_uvs(xyz, tris):
    # each separate piece (corners joined by triangles) mapped once across: u along its level
    # way, v up it
    parent = list(range(len(xyz)))

    def find(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i

    for t in tris:
        for k in (1, 2):
            parent[find(int(t[k]))] = find(int(t[0]))
    uv = np.full((len(xyz), 2), 0.5)
    groups = {}
    for i in range(len(xyz)):
        groups.setdefault(find(i), []).append(i)
    for g in groups.values():
        q = xyz[g]
        flat = q - q.mean(0)
        _, _, vt = np.linalg.svd(flat)
        normal = vt[2]
        across = np.cross([0.0, 1.0, 0.0], normal)
        if np.linalg.norm(across) < 1e-6:
            across = vt[0]
        across /= np.linalg.norm(across)
        up = np.cross(normal, across)
        if up[1] < 0:
            up = -up
        s, t = flat @ across, flat @ up
        # (u across the piece at each corner's height: a tapering pane still runs edge to edge)
        h = max(t.max() - t.min(), 1e-9)
        for j in range(len(g)):
            row = np.abs(t - t[j]) < 0.02 * h
            lo, hi = s[row].min(), s[row].max()
            uv[g[j], 0] = (s[j] - lo) / (hi - lo) if hi - lo > 1e-9 else (s[j] - s.min()) / max(s.max() - s.min(), 1e-9)
        uv[g, 1] = 1.0 - (t - t.min()) / max(t.max() - t.min(), 1e-9)  # (as glTF's: v runs down)
    return uv


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("glb")
    ap.add_argument("out_dir")
    ap.add_argument("name")
    ap.add_argument("--height", type=float, required=True)
    ap.add_argument("--bottom", type=float, default=0.0)
    ap.add_argument("--prefix", default="")
    ap.add_argument("--color", action="append", default=[], help="Material=r,g,b")
    ap.add_argument("--fullbright", action="append", default=[])
    ap.add_argument("--edges", action="append", default=[], help="Material=darkening at the edge (0-1)")
    a = ap.parse_args()

    data = open(a.glb, "rb").read()
    if data[:4] != b"glTF":
        raise SystemExit("not a .glb")
    pos = 12
    gltf, binary = None, b""
    while pos < len(data):
        length, kind = struct.unpack_from("<II", data, pos)
        chunk = data[pos + 8 : pos + 8 + length]
        if kind == 0x4E4F534A:
            gltf = json.loads(chunk)
        elif kind == 0x004E4942:
            binary = chunk
        pos += 8 + length

    def view(i):
        bv = gltf["bufferViews"][i]
        off = bv.get("byteOffset", 0)
        return binary[off : off + bv["byteLength"]]

    def accessor(i):
        acc = gltf["accessors"][i]
        raw = view(acc["bufferView"])[acc.get("byteOffset", 0) :]
        n = COMPONENTS[acc["type"]]
        return np.frombuffer(raw, dtype=TYPES[acc["componentType"]], count=acc["count"] * n).reshape(acc["count"], n)

    edges = {}
    for c in a.edges:
        k, v = c.split("=")
        edges[k] = float(v)
    colours = {}
    for c in a.color:
        k, v = c.split("=")
        colours[k] = tuple(int(x) for x in v.split(","))

    prims = []  # (positions, uvs or None, triangles, material index)
    for node in gltf["nodes"]:
        if "mesh" not in node:
            continue
        m = np.eye(4)
        if "matrix" in node:
            m = np.array(node["matrix"]).reshape(4, 4).T
        else:
            t = node.get("translation", [0, 0, 0])
            s = node.get("scale", [1, 1, 1])
            x, y, z, w = node.get("rotation", [0, 0, 0, 1])
            r = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                          [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                          [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
            m[:3, :3] = r * np.array(s)
            m[:3, 3] = t
        for p in gltf["meshes"][node["mesh"]]["primitives"]:
            draco = p.get("extensions", {}).get("KHR_draco_mesh_compression")
            if draco:
                import DracoPy
                mesh = DracoPy.decode(view(draco["bufferView"]))
                xyz = np.array(mesh.points, dtype=np.float64).reshape(-1, 3)
                tris = np.array(mesh.faces, dtype=np.int64).reshape(-1, 3)
                uv = None
                if "TEXCOORD_0" in draco["attributes"] and mesh.tex_coord is not None and len(mesh.tex_coord):
                    uv = np.array(mesh.tex_coord, dtype=np.float64).reshape(-1, 2)
            else:
                xyz = accessor(p["attributes"]["POSITION"]).astype(np.float64)
                tris = accessor(p["indices"]).reshape(-1, 3).astype(np.int64) if "indices" in p else np.arange(len(xyz)).reshape(-1, 3)
                uv = accessor(p["attributes"]["TEXCOORD_0"]).astype(np.float64) if "TEXCOORD_0" in p["attributes"] else None
            xyz = (np.c_[xyz, np.ones(len(xyz))] @ m.T)[:, :3]
            mat_name = gltf.get("materials", [{}] * (p.get("material", 0) + 1))[p.get("material", 0)].get("name")
            if uv is None and mat_name in edges:
                uv = piece_uvs(xyz, tris)
            prims.append((xyz, uv, tris, p.get("material", 0)))

    allp = np.vstack([p[0] for p in prims])
    lo, hi = allp.min(0), allp.max(0)
    scale = a.height / (hi[1] - lo[1])
    centre = (lo + hi) / 2

    os.makedirs(a.out_dir, exist_ok=True)
    names = {}
    for i, mat in enumerate(gltf.get("materials", [])):
        nm = a.prefix + mat.get("name", f"m{i}").lower().replace(" ", "_")
        names[i] = nm
        pbr = mat.get("pbrMetallicRoughness", {})
        tex = pbr.get("baseColorTexture")
        if tex is not None:
            img = gltf["images"][gltf["textures"][tex["index"]].get("extensions", {}).get("EXT_texture_webp", {}).get("source", gltf["textures"][tex["index"]].get("source", 0))]
            pic = Image.open(io.BytesIO(view(img["bufferView"]))).convert("RGBA")
        else:
            rgb = colours.get(mat.get("name"), tuple(int(round(c * 255)) for c in pbr.get("baseColorFactor", [1, 1, 1, 1])[:3]))
            if mat.get("name") in edges:
                n = 64
                yy, xx = np.mgrid[0:n, 0:n]
                d = np.maximum(np.abs(xx - (n - 1) / 2), np.abs(yy - (n - 1) / 2)) / ((n - 1) / 2)  # (0 middle, 1 edge)
                k = 1.0 - edges[mat.get("name")] * np.clip((d - 0.4) / 0.6, 0, 1) ** 2
                px = (np.array(rgb, dtype=np.float64)[None, None, :] * k[:, :, None]).round().astype(np.uint8)
                pic = Image.fromarray(np.dstack([px, np.full((n, n), 255, np.uint8)]), "RGBA")
            else:
                pic = Image.new("RGBA", (4, 4), rgb + (255,))
        pic.save(os.path.join(a.out_dir, nm + ".png"))
        if mat.get("name") in a.fullbright:
            pic.save(os.path.join(a.out_dir, nm + "_fullbright.png"))

    lines = [f"# {a.name}: from {os.path.basename(a.glb)}, {a.height:g} units tall, bottom at y = {a.bottom:g}"]
    vt_lines, f_lines = [], []
    nv = nt = 0
    for xyz, uv, tris, mi in prims:
        for q in xyz:
            x = (q[0] - centre[0]) * scale
            y = (q[1] - lo[1]) * scale + a.bottom
            z = (q[2] - centre[2]) * scale
            lines.append(f"v {x:.1f} {y:.1f} {z:.1f}")
        if uv is not None:
            for t in uv:
                vt_lines.append(f"vt {t[0]:.5f} {1.0 - t[1]:.5f}")  # (glTF's v runs down)
        else:
            vt_lines.append("vt 0.5 0.5")
        f_lines.append(f"usemtl {names.get(mi, 'm0')}")
        for t in tris:
            if uv is not None:
                f_lines.append("f " + " ".join(f"{nv + k + 1}/{nt + k + 1}" for k in t))
            else:
                f_lines.append("f " + " ".join(f"{nv + k + 1}/{nt + 1}" for k in t))
        nv += len(xyz)
        nt += len(uv) if uv is not None else 1
    with open(os.path.join(a.out_dir, a.name + ".obj"), "w", newline="\n") as f:
        f.write("\n".join(lines + vt_lines + f_lines) + "\n")
    print(f"{a.name}.obj: {nv} corners, {sum(len(p[2]) for p in prims)} triangles, scale {scale:.2f}; pictures: {', '.join(sorted(names.values()))}")


if __name__ == "__main__":
    main()
