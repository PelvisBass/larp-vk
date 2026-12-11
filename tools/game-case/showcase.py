#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Pictures of game cases, for people: the game's outputs beside ours.

    showcase.py <out folder> <rig> <final-frame case> <shadow case> <gbuffer case> <lut case>

Writes PNGs and an index.html into <out folder>. They show game content:
keep the folder outside the repository (CONTRIBUTING rule: only derived
numbers go in git).
"""
import json
import os
import subprocess
import sys

import numpy as np
from PIL import Image


def case_lines(case):
    return [l.split() for l in open(os.path.join(case, "case.txt")) if l.strip()]


def rgba8(path, w, h, pitch):
    a = np.fromfile(path, np.uint8)[: pitch * h].reshape(h, pitch)[:, : w * 4]
    return a.reshape(h, w, 4)


def run_ours(rig, case, prefix):
    """Replay the case, keeping our targets as raw files; returns the verdict line."""
    env = dict(os.environ, LARPVK_CASE_SAVE=prefix)
    r = subprocess.run([rig, "gamecase", case], env=env, capture_output=True, text=True)
    return (r.stdout.strip().splitlines() or ["?"])[-1]


def save(img, out, name, maxw=None):
    im = Image.fromarray(img)
    if maxw and im.width > maxw:
        im = im.resize((maxw, round(im.height * maxw / im.width)), Image.LANCZOS)
    im.save(os.path.join(out, name))
    return name


def diff_map(a, b):
    """White where a and b differ, dark grey where they match."""
    d = np.any(a != b, axis=2)
    m = np.full(a.shape[:2] + (3,), 24, np.uint8)
    m[d] = (255, 60, 60)
    return m, int(d.sum())


def final_frame(out, rig, case, facts):
    t = next(l for l in case_lines(case) if l[0] == "target")
    fmt, w, h, pitch, file = int(t[2]), int(t[3]), int(t[4]), int(t[5]), t[6]
    verdict = run_ours(rig, case, os.path.join(out, "tmp-final-"))
    game = rgba8(os.path.join(case, file), w, h, pitch)
    ours = rgba8(os.path.join(out, "tmp-final-0.bin"), w, h, pitch)
    os.remove(os.path.join(out, "tmp-final-0.bin"))
    save(game[:, :, :3], out, "final-game.png", 1280)
    save(ours[:, :, :3], out, "final-ours.png", 1280)
    m, n = diff_map(game, ours)
    save(m, out, "final-diff.png", 1280)
    # A crop at full size: detail survives.
    cy, cx = h // 2, w // 2
    save(np.concatenate([game[cy - 180:cy + 180, cx - 320:cx + 320, :3], ours[cy - 180:cy + 180, cx - 320:cx + 320, :3]], 1),
         out, "final-crop.png")
    facts["final"] = {"w": w, "h": h, "format": fmt, "pixels": w * h, "differ": n, "verdict": verdict}


def depth16(path, w, h, pitch):
    return np.fromfile(path, np.uint16)[: (pitch // 2) * h].reshape(h, pitch // 2)[:, :w]


def shadow(out, case, facts):
    d = next(l for l in case_lines(case) if l[0] == "depth")
    # depth <fmt> <w> <h> <pitch> <before> <out>
    w, h, pitch = int(d[2]), int(d[3]), int(d[4])
    before = depth16(os.path.join(case, d[5]), w, h, pitch)
    after = depth16(os.path.join(case, d[6]), w, h, pitch)
    def shade(z):
        v = z.astype(np.float32) / 65535.0
        lo, hi = np.percentile(v[v < 1], [1, 99]) if np.any(v < 1) else (0, 1)
        g = np.clip((v - lo) / max(hi - lo, 1e-6), 0, 1)
        g = (255 * (1 - g)).astype(np.uint8)  # near = bright
        g[z == 65535] = 0
        return np.stack([g, g, g], 2)
    a = shade(after)
    changed = before != after
    hl = a.copy()
    hl[changed] = (0.35 * hl[changed] + 0.65 * np.array([80, 200, 255])).astype(np.uint8)
    save(a, out, "shadow-atlas.png", 512)
    save(hl, out, "shadow-draw.png", 512)
    facts["shadow"] = {"w": w, "h": h, "changed": int(changed.sum())}


def gbuffer(out, case, facts):
    names = []
    for l in case_lines(case):
        if l[0] != "target":
            continue
        k, w, h, pitch = int(l[1]), int(l[3]), int(l[4]), int(l[5])
        src = l[6]  # the game's targets after the draw: the frame's G-buffer so far
        img = rgba8(os.path.join(case, src), w, h, pitch)[:, :, :3]
        names.append(save(img, out, f"gbuffer-{k}.png", 640))
    facts["gbuffer"] = {"targets": len(names)}


def lut(out, case, facts):
    img = next(l for l in case_lines(case) if l[0] == "image")
    w, h, pitch, depth = int(img[3]), int(img[4]), int(img[5]), int(img[-1])
    raw = np.fromfile(os.path.join(case, img[7]), np.float16)
    vol = raw.reshape(depth, h, pitch // 2)[:, :, : w * 4].reshape(depth, h, w, 4)[..., :3].astype(np.float32)
    v = np.clip(vol / max(float(np.percentile(vol, 99.5)), 1e-6), 0, 1) ** (1 / 2.2)
    tiles = [v[z] for z in range(depth)]
    cols = 11
    rows = [np.concatenate(tiles[r * cols:(r + 1) * cols], 1) for r in range(depth // cols)]
    strip = (255 * np.concatenate(rows, 0)).astype(np.uint8)
    save(np.kron(strip, np.ones((4, 4, 1), np.uint8)), out, "lut.png")
    facts["lut"] = {"size": [w, h, depth]}


def main():
    out, rig, final_case, shadow_case, gb_case, lut_case = sys.argv[1:7]
    os.makedirs(out, exist_ok=True)
    facts = {}
    final_frame(out, rig, final_case, facts)
    shadow(out, shadow_case, facts)
    gbuffer(out, gb_case, facts)
    lut(out, lut_case, facts)
    json.dump(facts, open(os.path.join(out, "facts.json"), "w"), indent=1)
    print(json.dumps(facts, indent=1))


if __name__ == "__main__":
    main()
