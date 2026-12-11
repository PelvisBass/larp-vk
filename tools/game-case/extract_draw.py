#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Draw cases: extract.py's counterpart for draws (W2, graphics).

From a probe capture (frame dump plus the pass recorder's recording), each
recorded draw of a program (any of its stages' container hashes) becomes a
case folder for `larpvk_rig gamecase`:

  case.txt                          (format below)
  <stage>-skeleton.txt, <stage>-sig.txt    for vertex or mesh, and pixel if any
  in-<stage>-<slot>-<k>.bin         a texture the draw reads, rows <pitch> apart
  const-<stage>-<slot>-<k>.bin      a constant block or buffer view, as the card
                                    had it (no card copy: no case)
  root-<stage>-<reg>.bin            a root buffer view's first 4 KiB
  before-target-<k>.bin, out-target-<k>.bin   a render target before and after
  before-depth.bin, out-depth.bin   the depth target before and after

case.txt, beside extract.py's `program`, `user`, `texture` and `raw` lines:
  draw <vertices> <instances> <first vertex> <first instance>
  draw mesh <x> <y> <z>                              (a mesh program's groups)
  module <stage> <skeleton hash>
  viewport <x> <y> <w> <h> <min depth> <max depth>   (D3D: y down)
  scissor <left> <top> <right> <bottom>
  raster <cull 1 none, 2 front, 3 back> <front counter-clockwise 0/1>
  blend <enable 0/1> <src> <dst> <op> <write mask>   (D3D12 values, target 0)
  blendt <k> <enable> <src> <dst> <op> <src a> <dst a> <op a> <mask>   (each target)
  target <k> <dxgi format> <w> <h> <pitch> out-target-<k>.bin [before-target-<k>.bin]
  depth <dxgi format> <w> <h> <pitch> before-depth.bin out-depth.bin
  depthstate <test> <write> <func> <bias> <bias clamp> <slope bias> <clip>
  root t<reg> root-<stage>-<reg>.bin                 a root buffer view
  sampler <n> <filter> <u> <v> <w> <bias> <anisotropy> <compare> <border> <min lod> <max lod>
    (the pixel program's immediate sampler s<n>, D3D12 static sampler
    values; `vsampler` the same for the vertex or mesh program)
  (a texture line may end in "depth <d>", a volume, or "layers <n>", an
  array: slices h rows apart)

Taken: draws and indirect mesh draws of one record. Without a copy of a
target before the draw, the rig fills it with a sentinel and compares
only. Views reach their position through the root slot's table (the
dump's `u<i>=<v>@s<slot>T`; the recorder's `t<slot>`).

Game data: the case folders hold the game's own data. Keep them outside the
repository. This script holds none.

Usage: extract_draw.py <capture> <program hash> <emit.log> <skeletons> <sigs> <samplers> <out>
  samplers: the probe's LARPVK_SAMPLER_DUMP file (larp translate): per program its
    user-data entries and immediate samplers
"""
import glob
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from extract import BC_FORMATS, fnv, packs, read_named  # noqa: E402

COPY = re.compile(
    r"  copy (?:file (?P<file>\S+)|same-as exec (?P<same>\d+)) role (?P<role>in|out|before) place "
    r"(?:(?P<stage>\w+) t(?P<slot>\d+)\+(?P<entry>\d+) (?P<kind>\w+)(?P<array> array)?|target (?P<target>\d+)|(?P<depth>depth)(?P<tested> \(tested\))?)"
    r" resource \S+ .*format (?P<format>\d+) footprint \d+ size (?P<w>\d+)x(?P<h>\d+)x(?P<d>\d+) box \S+ pitch (?P<pitch>\d+) rows (?P<rows>\d+)")
# The probe records title heap slots a program indexes directly as this slot.
HEAP_SLOT = 250

CONST = re.compile(
    r"  constants place (?:(?P<stage>\w+) (?:t(?P<slot>\d+)\+(?P<entry>\d+) (?:cbv|buf(?: fmt(?P<fmt>\d+) dim\d+)?)|root(?P<root>\d+) srv)|(?P<args>indirect arguments))"
    r" address (?P<address>\S+) bytes (?P<bytes>\d+) view (?P<view>\d+) .*? submission (?P<submit>\S+)(?: \([^)]*\))? card (?P<card>\S+)(?P<why>.*)")


def records(folder, program):
    """The recorded executions of any program with a stage `program`."""
    execs, cur, files = [], None, {}
    for line in open(os.path.join(folder, "index.txt")):
        if line.startswith("exec "):
            cur = None
            m = re.match(r"exec (\d+) frame (\d+) .* program (\S+) what (.*)$", line.rstrip("\n"))
            if not m:
                continue
            stages = dict(p.split(":") for p in m[3].split(","))
            if program not in stages.values():
                continue
            cur = {"id": int(m[1]), "frame": int(m[2]), "stages": stages, "what": m[4], "copies": [], "consts": []}
            execs.append(cur)
        elif line.startswith("  copy "):
            m = COPY.match(line)
            if not m:
                continue
            g = m.groupdict()
            num = lambda k: g[k] and int(g[k])  # noqa: E731
            key = (g["stage"], g["slot"], g["entry"], g["target"], g["depth"], g["role"])
            if g["file"]:
                files.setdefault(cur and cur["id"], {})[key] = g["file"]
            if not cur:
                continue
            # A copy the recorder made once and names again: the earlier exec's file.
            name = g["file"] or files.get(int(g["same"]), {}).get(key) or files.get(int(g["same"]), {}).get(key[:-1] + ("in",))
            cur["copies"].append({"file": name, "role": g["role"], "stage": g["stage"], "slot": num("slot"),
                                  "entry": num("entry"), "kind": g["kind"], "array": bool(g["array"]),
                                  "target": num("target"), "depth": bool(g["depth"]), "tested": bool(g["tested"]),
                                  "format": int(g["format"]), "size": (int(g["w"]), int(g["h"]), int(g["d"])),
                                  "pitch": int(g["pitch"]), "rows": int(g["rows"])})
        elif cur and line.startswith("  constants place "):
            m = CONST.match(line.rstrip("\n"))
            if m:
                g = m.groupdict()
                num = lambda k: g[k] and int(g[k])  # noqa: E731
                cur["consts"].append({"stage": g["stage"], "slot": num("slot"), "entry": num("entry"), "root": num("root"),
                                      "args": bool(g["args"]), "bytes": int(g["bytes"]), "view": int(g["view"]), "address": int(g["address"], 16), "fmt": num("fmt"), "submit": g["submit"],
                                      "card": g["card"], "why": g["why"].strip()})
    return execs


def records_of(path):
    """A frame dump's operations, one a string: a descriptor's description
    can span lines, and an operation's line starts with its number."""
    cur = None
    for line in open(path):
        if re.match(r"\d+ ", line):
            if cur is not None:
                yield cur
            cur = line.rstrip("\n")
        elif cur is not None:
            cur += " " + line.strip()
    if cur is not None:
        yield cur


def dumped(capture, stages):
    """The first dump record of the stages: state, viewport and each stage's user data."""
    bracket = "[" + ", ".join(f"{s} {h}" for s, h in stages.items()) + "]"
    for path in sorted(glob.glob(os.path.join(capture, "frame-*-ops.txt"))):
        for line in records_of(path):
            if bracket not in line:
                continue
            st = re.search(r"depth (\S+(?: \S+ \S+)?) state \[(.*?)\] scissor \[(\d+) (\d+) (\d+) (\d+)\] viewport \[(\S+) (\S+) (\S+) (\S+) depth (\S+)\.\.(\S+)\]", line)
            if not st:
                continue
            words = {}
            for part in line.split(" | ")[1:]:
                h, _, rest = part.partition(":")
                h = h.strip()
                for stage, hh in stages.items():
                    if h == hh:
                        words[stage] = [(int(i), int(v, 16), int(s), t == "T") for i, v, s, t in re.findall(r" u(\d+)=(0x[0-9a-f]+)@s(\d+)(T?)", rest)]
            state = st[2]
            if not state and os.environ.get("EXTRACT_GUESS_STATE"):
                # Debugging only: dumps before 2026-12-09 night have no state for mesh pipelines.
                state = os.environ["EXTRACT_GUESS_STATE"]
            parsed = parse_state(state)
            if parsed is None:
                sys.exit("the dump has no pipeline state for the program (a probe build before mesh pipelines had one)")
            return {"depth": st[1], "scissor": [int(st[i]) for i in (3, 4, 5, 6)],
                    "viewport": [st[i] for i in (7, 8, 9, 10, 11, 12)], "stages": words, **parsed}
    return None


def parse_state(state):
    """A pipeline's state as the probe writes it (`pipeline/host.rs`): cull, blend, depth, bias, per-target blend."""
    cull = re.search(r"cull (\d+) front-ccw (\w+)", state)
    blend = re.search(r"blend (\w+) src (\d+) dst (\d+) op (\d+) mask (0x[0-9a-f]+)", state)
    if not cull or not blend:
        return None
    dtest = re.search(r"depth (\w+) write (\d+) func (\d+)", state)
    bias = re.search(r"bias (\S+) clamp (\S+) slope (\S+) clip (\w+)", state)
    rtv = re.search(r"rtv \[([\d ]*)\]", state)
    tgt = re.search(r"targets \[(.*?)\]$", state)
    per = [t.split() for t in tgt[1].split(", ")] if tgt else []
    return {"cull": (int(cull[1]), cull[2] == "true"),
            "blend": (blend[1] == "true", int(blend[2]), int(blend[3]), int(blend[4]), int(blend[5], 16)),
            "dtest": (dtest[1] == "true", int(dtest[2]), int(dtest[3])) if dtest else (False, 0, 8),
            "bias": (bias[1], bias[2], bias[3], bias[4] == "true") if bias else None,
            "per": per, "rtv": [int(x) for x in rtv[1].split()] if rtv else []}


def module_of(emit_log, container):
    mods = {l.split()[0] for l in open(emit_log) if f" c={container}" in l and " ok " in l}
    return mods.pop() if len(mods) == 1 else None


def samplers_of(samp_path, container):
    return [w for w in next((l.split()[2:] for l in open(samp_path) if l.startswith(container + " ")), []) if w.startswith("s")]


def main():
    capture, program, emit_log, skel_path, sig_path, samp_path, outdir = sys.argv[1:8]
    folder = glob.glob(os.path.join(capture, "record-toggle-*"))[0]
    table = packs(folder)
    execs = records(folder, program)
    if not execs:
        sys.exit("no recorded draws of that program")
    stages = execs[0]["stages"]
    first = "mesh" if "mesh" in stages else "vertex"
    if first not in stages:
        sys.exit(f"stages {sorted(stages)}: no vertex or mesh program")
    d = dumped(capture, stages)
    if not d:
        sys.exit("the program is in no frame dump")
    mods = {s: module_of(emit_log, h) for s, h in stages.items()}
    if None in mods.values():
        sys.exit(f"modules not found: {mods}")
    skel = {}
    with open(skel_path, "rb") as f:
        for line in f:
            line = line.rstrip(b"\n")
            h = f"{fnv(line):016x}"
            for stage, k in mods.items():
                if h == k:
                    skel[stage] = line
    sigs = {stage: next((l.split(" ", 1)[1].rstrip("\n") for l in open(sig_path) if l.startswith(k + " ")), None)
            for stage, k in mods.items()}
    if len(skel) != len(mods) or None in sigs.values():
        sys.exit("skeleton or signature lines missing")
    # Table roots by root slot: the stages of a draw share the title's root signature.
    bases, user = {}, {}
    for stage, words in d["stages"].items():
        for i, v, s, is_table in words:
            if user.get(i, v) != v:
                sys.exit(f"user dword {i} differs between the stages")
            user[i] = v
            if is_table:
                bases[s] = v // 32
    # The probe copies a large view (root views, buffer views) once per frame
    # and address: the index names each execution's file, the pack has the first's.
    # (Any program's execution: the frame's first copy may be another program's.)
    shared_copies, frame = {}, None
    for line in open(os.path.join(folder, "index.txt")):
        if line.startswith("exec "):
            frame = int(line.split()[3])
        elif line.startswith("  constants place ") and frame is not None:
            m = CONST.match(line.rstrip("\n"))
            if m and m["card"] in table and int(m["bytes"]) > 1 << 20:
                shared_copies.setdefault((frame, int(m["address"], 16)), m["card"])
    made, written = 0, {}
    for e in execs:
        lines = [f"program {','.join(stages.values())}"] + [f"module {s} {m}" for s, m in mods.items()]
        files, ok, why = {}, True, "a view or target the case cannot hold"
        what = e["what"]
        # Probe builds since 2026-12-09 night: this execution's viewport,
        # scissor and user data after the command (the dump has one draw's).
        viewport, scissor, euser, ebases = d["viewport"], d["scissor"], user, bases
        m = re.search(r" viewport \[(\S+) (\S+) (\S+) (\S+) depth (\S+)\.\.(\S+)\]", what)
        if m:
            viewport = list(m.groups())
        m = re.search(r" scissor \[(-?\d+) (-?\d+) (-?\d+) (-?\d+)\]", what)
        if m:
            scissor = [int(x) for x in m.groups()]
        m = re.search(r" user \[(.*?) \]", what)
        if m:
            euser, ebases = {}, {}
            for i, v, sl, t in re.findall(r"\w+:u(\d+)=(0x[0-9a-f]+)@s(\d+)(T?)", m[1]):
                if euser.get(int(i), int(v, 16)) != int(v, 16):
                    ok, why = False, f"user dword {i} differs between the stages"
                euser[int(i)] = int(v, 16)
                if t:
                    ebases[int(sl)] = int(v, 16) // 32
        ds = d
        m = re.search(r" state \[(.*?)\] user \[", what)
        if m:
            parsed = parse_state(m[1])
            if parsed:
                ds = {**d, **parsed}
        what = re.sub(r" (viewport|scissor|state|user) \[.*$", "", what)
        m = re.match(r"draw (\d+)x(\d+) from (\d+) instance (\d+)$", what)
        if m:
            lines.append("draw {} {} {} {}".format(*m.groups()))
        elif what.startswith("indirect kind 10 max 1 ") and first == "mesh":
            args = [c for c in e["consts"] if c["args"]]
            if not args or args[0]["card"] == "-":
                ok, why = False, "indirect mesh draw: no copy of its arguments"
            else:
                # The index names the copy as a constant block's (`c<k>-card.bin`);
                # the pack has it as `e<id>-args.bin` (the probe's `passrec::arguments`).
                name = next((n for n in table if n.endswith(f"-e{e['id']}-args.bin")), args[0]["card"])
                x, y, z = struct.unpack_from("<3I", read_named(folder, table, name))
                lines.append(f"draw mesh {x} {y} {z}")
        elif re.match(r"mesh (\d+)$", what):
            lines.append(f"draw mesh {what.split()[1]} 1 1")
        else:
            ok, why = False, f"a command not taken yet: {what}"
        lines += ["viewport " + " ".join(viewport), "scissor {} {} {} {}".format(*scissor),
                  "raster {} {}".format(ds["cull"][0], int(ds["cull"][1])),
                  "blend {} {} {} {} {}".format(int(ds["blend"][0]), *ds["blend"][1:])]
        for k, t in enumerate(ds["per"]):
            if len(t) == 8:
                lines.append(f"blendt {k} {int(t[0] == 'true')} {' '.join(t[1:7])} {int(t[7], 16)}")
        lines += [f"user {i} {v:#x}" for i, v in sorted(euser.items())]
        for stage, word in (("pixel", "sampler"), (first, "vsampler")):
            if stage in stages:
                for s in samplers_of(samp_path, stages[stage]):
                    n, _, vals = s.partition("=")
                    v = vals.split(",")
                    lines.append(f"{word} {n[1:]} {int(v[0], 16)} " + " ".join(v[1:]))
        depth = {}
        for c in e["copies"] if ok else []:
            w, h, layers = c["size"]
            if not c["file"]:
                ok, why = False, f"a copy named as an earlier one the index does not have ({c})"
                break
            # A volume comes whole (rows = h × depth); an array's slices each.
            # Block-compressed formats (BC1..BC7) store (h+3)//4 block rows per slice.
            h_rows = (h + 3) // 4 if c["format"] in BC_FORMATS else h
            if c["rows"] != h_rows * layers or (layers > 1 and (c["target"] is not None or c["depth"])):
                why = f"{c['file']}: {c['rows']} rows of a {w}x{h}x{layers} copy (only part of it, or a layered target)"
                ok = False
                break
            h_all = h_rows * layers
            raw = read_named(folder, table, c["file"])
            raw += bytes(c["pitch"] * h_all - len(raw)) if len(raw) < c["pitch"] * h_all else b""
            raw = raw[: c["pitch"] * h_all]
            if c["target"] is not None:
                k = c["target"]
                name = f"{'out' if c['role'] == 'out' else 'before'}-target-{k}.bin"
                depth.setdefault(("t", k), {"format": c["format"], "w": w, "h": h, "pitch": c["pitch"]})[c["role"]] = name
            elif c["depth"]:
                name = f"{'out' if c['role'] == 'out' else 'before'}-depth.bin"
                entry = depth.setdefault(("d", 0), {"format": c["format"], "w": w, "h": h, "pitch": c["pitch"]})
                entry[c["role"]] = name
                if c["tested"]:  # read only: the same after
                    entry["out"] = name
            elif c["role"] == "in" and c["kind"] == "srv":
                base = ebases.get(c["slot"])
                if base is None:
                    why = f"texture {c['stage']} t{c['slot']}: no table user dword for slot {c['slot']} in the dump"
                    ok = False
                    break
                name = f"in-{c['stage']}-{c['slot']}-{c['entry']}.bin"
                extra = "" if layers == 1 else f" layers {layers}" if c["array"] else f" depth {layers}"
                lines.append(f"texture {base + c['entry']} {c['format']} {w} {h} {c['pitch']} {name}{extra}")
            else:
                why = f"{c['file']}: a {c['role']} copy of kind {c['kind']} (storage views are not taken yet)"
                ok = False
                break
            files[name] = raw
        for (kind, k), t in sorted(depth.items()):
            if "out" not in t:
                ok, why = False, f"{'target ' + str(k) if kind == 't' else 'depth'}: no copy after the draw"
                break
            if kind == "t":
                # The view's format (the pipeline's RTV format: a typeless
                # resource drawn through an sRGB view encodes), else the resource's.
                fmt = ds["rtv"][k] if k < len(ds["rtv"]) and ds["rtv"][k] else t["format"]
                lines.append(f"target {k} {fmt} {t['w']} {t['h']} {t['pitch']} {t['out']}" + (f" {t['before']}" if "before" in t else ""))
            else:
                if "before" not in t:
                    ok, why = False, "depth: no copy before the draw"
                    break
                lines.append(f"depth {t['format']} {t['w']} {t['h']} {t['pitch']} {t['before']} {t['out']}")
                b = ds["bias"] or ("0", "0", "0", True)
                lines.append(f"depthstate {int(ds['dtest'][0])} {ds['dtest'][1]} {ds['dtest'][2]} {b[0]} {b[1]} {b[2]} {int(b[3])}")
        for c in e["consts"] if ok else []:
            if c["args"]:
                continue
            # The card's bytes only: the card may have written them, and
            # then the title's (bind, submission) are stale.
            src = c["card"]
            if c["bytes"] < c["view"] and c["root"] is None and c["slot"] == HEAP_SLOT:
                print(f"exec {e['id']}: note: heap slot {c['entry']}: {c['bytes']} of the view's {c['view']} bytes copied (reads past them give 0)")
            elif c["bytes"] < c["view"] and c["root"] is None:
                why = f"constants {c['stage']} t{c['slot']}+{c['entry']}: {c['bytes']} of the view's {c['view']} bytes copied"
                ok = False
                break
            if src == "-":
                place = f"root{c['root']}" if c["root"] is not None else f"t{c['slot']}"
                why = f"constants {c['stage']} {place}: no card copy ({c['why'] or '?'})"
                ok = False
                break
            src = src if src in table else shared_copies.get((e["frame"], c["address"]), src)
            if src not in table:
                place = f"root{c['root']}" if c["root"] is not None else f"t{c['slot']}+{c['entry']}"
                why, ok = f"constants {c['stage']} {place}: its copy is not in the packs", False
                break
            if c["root"] is not None:
                name = f"root-{c['stage']}-{c['root']}.bin"
                files[name] = ("copy", src)
                lines.append(f"root t{c['root']} {name}")
                continue
            if c["slot"] == HEAP_SLOT:
                # A title heap slot the program indexes directly (`LARP_RECORD_HEAP`).
                # Format 0: a raw (byte address) view.
                name = f"heap-{c['entry']}.bin"
                files[name] = ("copy", src)
                lines.append(f"tbuf {c['entry']} {c['fmt'] or 0} {name}")
                continue
            base = ebases.get(c["slot"])
            if base is None:
                why = f"constants {c['stage']} t{c['slot']}: no table user dword for slot {c['slot']} in the dump"
                ok = False
                break
            name = f"const-{c['stage']}-{c['slot']}-{c['entry']}.bin"
            files[name] = ("copy", src)
            if c["fmt"]:
                lines.append(f"buf {base + c['entry']} {c['fmt']} {name}")
            else:
                lines.append(f"raw {base + c['entry']} {name}")
        if ok and not any(l.startswith(("target ", "depth ")) for l in lines):
            ok, why = False, "no render or depth target copied"
        if not ok:
            print(f"exec {e['id']}: {why}")
            continue
        case = os.path.join(outdir, f"{program}-e{e['id']}")
        os.makedirs(case, exist_ok=True)
        for name, data in files.items():
            path = os.path.join(case, name)
            if isinstance(data, tuple):
                # A constant copy: read when written, and one file for every
                # case that names the same copy (geometry pools are 100+ MiB).
                src = data[1]
                if src in written and os.path.exists(written[src]):
                    if os.path.exists(path):
                        os.remove(path)
                    os.link(written[src], path)
                    continue
                data = read_named(folder, table, src)
                written[src] = path
            open(path, "wb").write(data)
        for stage in mods:
            open(os.path.join(case, f"{stage}-skeleton.txt"), "wb").write(skel[stage] + b"\n")
            open(os.path.join(case, f"{stage}-sig.txt"), "w").write(sigs[stage] + "\n")
        open(os.path.join(case, "case.txt"), "w").write("\n".join(lines) + "\n")
        made += 1
    print(f"{made} case(s)")


if __name__ == "__main__":
    main()
