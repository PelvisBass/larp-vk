#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turn a probe capture of the game into replay cases (W2, real programs).

A capture is a folder the probe build of the fork wrote with
LARP_CAPTURE: frame dumps (frame-<n>-ops.txt, for frames asked for with a
file `now`) and the fork's pass recorder's continuous recording
(record-toggle-<n>/, LARP_RECORD with LARPVK_RECORD_AT or a file `record`).
For each execution of the program that the recorder kept in full and that a
frame dump also lists, this writes a case folder:

  case.txt      what the rig needs, one item a line (format below)
  skeleton.txt  the program's skeleton line (LARPVK_SKELETON_DUMP)
  sig.txt       its signature line, without the hash (LARPVK_SIG_DUMP)
  in-<k>.bin, out-<k>.bin   texture contents before and after, rows <pitch> bytes apart
  const-<k>.bin             a constant block or buffer view's bytes as the card read them
  root-<reg>.bin            a root buffer view's bytes as the card read them
  heap-<slot>.bin           a directly indexed title heap buffer view (LARP_RECORD_HEAP)

case.txt:
  program <container hash>
  module <skeleton hash>
  groups <x> <y> <z>
  user <dword> <value>                  user data as the host shader reads it
  image <title slot> <dxgi format> <w> <h> <pitch> in-<k>.bin out-<k>.bin   a storage view
  texture <title slot> <dxgi format> <w> <h> <pitch> in-<k>.bin              a sampled view
  (either may end in "depth <d>" for a 3D texture or "layers <n>" for a 2D array)
  raw <title slot> const-<k>.bin        a constant block or untyped buffer view
  buf <title slot> <dxgi format> const-<k>.bin   a typed table buffer view (format 0 = raw)
  tbuf <heap slot> <dxgi format> heap-<slot>.bin a directly indexed title heap buffer view
  root t<reg> root-<reg>.bin            a root buffer view

Game data: the case folders hold the game's own data. Keep them outside the
repository (with the capture). This script holds none.

Usage: extract.py [--all] <capture> <program hash> <emit.log> <skeletons> <sigs> <out>
  emit.log: LARPVK_EMIT_OUT's log with c= (container) hashes
  skeletons, sigs: LARPVK_SKELETON_DUMP / LARPVK_SIG_DUMP files of the same run
  --all: also executions in frames not dumped (user data from a dumped one)
"""
import glob
import os
import re
import sys

# Block-compressed DXGI formats (BC1..BC7: 4x4 texel blocks).
BC_FORMATS = set(range(70, 85)) | set(range(94, 100))

# The probe records title heap slots a program indexes directly as this slot.
HEAP_SLOT = 250

COPY = re.compile(
    r"  copy (?:file (?P<file>\S+)|same-as exec (?P<same>\d+)) role (?P<role>in|out|before) place "
    r"compute t(?P<slot>\d+)\+(?P<entry>\d+) (?P<kind>\w+)(?P<array> array)? "
    r"resource (?P<resource>0x[0-9a-f]+) .*format (?P<format>\d+) footprint \d+ "
    r"size (?P<w>\d+)x(?P<h>\d+)x(?P<d>\d+) box \S+ pitch (?P<pitch>\d+) rows (?P<rows>\d+)")

CONST = re.compile(
    r"  constants place compute (?:t(?P<slot>\d+)\+(?P<entry>\d+) (?P<ckind>cbv|buf(?: fmt(?P<fmt>\d+) dim\d+)?)|root(?P<root>\d+) srv)"
    r" address (?P<address>0x[0-9a-f]+) bytes (?P<bytes>\d+)(?: view (?P<view>\d+))? .*? card (?P<card>\S+)(?P<why>.*)")


def fnv(s: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in s:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def packs(folder):
    """name -> (file, first byte, bytes, extra words) from packs.txt."""
    out = {}
    with open(os.path.join(folder, "packs.txt")) as f:
        for line in f:
            w = line.split()
            if len(w) >= 4:
                out[w[0]] = (os.path.join(folder, w[1]), int(w[2]), int(w[3]), w[4:])
    return out


def read_named(folder, table, name):
    path = os.path.join(folder, name)
    if os.path.exists(path):
        return open(path, "rb").read()
    file, first, n, _ = table[name]
    with open(file, "rb") as f:
        f.seek(first)
        return f.read(n)


def records(folder, program):
    """Executions of `program` kept in full: frame, groups, copies, constants/buffers."""
    execs, cur, files = [], None, {}
    for line in open(os.path.join(folder, "index.txt")):
        if line.startswith("exec "):
            cur = None
            m = re.match(r"exec (\d+) frame (\d+) .* program compute:(\w+) what dispatch (\d+)x(\d+)x(\d+)(.*)$", line.rstrip("\n"))
            if m and m[3] == program:
                cur = {"id": int(m[1]), "frame": int(m[2]), "groups": tuple(int(m[i]) for i in (4, 5, 6)),
                       "tail": m[7], "copies": [], "consts": []}
                execs.append(cur)
        elif line.startswith("  copy "):
            m = COPY.match(line)
            if not m:
                continue
            g = m.groupdict()
            key = (int(g["slot"]), int(g["entry"]), g["role"])
            if g["file"]:
                files.setdefault(cur and cur["id"], {})[key] = g["file"]
            if not cur:
                continue
            name = g["file"] or files.get(int(g["same"]), {}).get(key) or files.get(int(g["same"]), {}).get(key[:-1] + ("in",))
            cur["copies"].append({"file": name, "role": g["role"], "slot": int(g["slot"]), "entry": int(g["entry"]),
                                  "kind": g["kind"], "array": bool(g["array"]), "resource": int(g["resource"], 16),
                                  "format": int(g["format"]), "size": (int(g["w"]), int(g["h"]), int(g["d"])),
                                  "pitch": int(g["pitch"]), "rows": int(g["rows"])})
        elif cur and line.startswith("  constants place "):
            m = CONST.match(line.rstrip("\n"))
            if m:
                g = m.groupdict()
                num = lambda k: g[k] is not None and int(g[k])  # noqa: E731
                cur["consts"].append({
                    "slot": int(g["slot"]) if g["slot"] is not None else None,
                    "entry": int(g["entry"]) if g["entry"] is not None else None,
                    "root": int(g["root"]) if g["root"] is not None else None,
                    "is_buf": bool(g["ckind"] and g["ckind"].startswith("buf")),
                    "fmt": int(g["fmt"]) if g["fmt"] is not None else None,
                    "address": int(g["address"], 16),
                    "bytes": int(g["bytes"]),
                    "view": int(g["view"]) if g["view"] is not None else int(g["bytes"]),
                    "card": g["card"],
                    "why": g["why"].strip(),
                })
    return [e for e in execs if any(c["role"] == "out" for c in e["copies"])]


def dumped(capture, program):
    """Dispatches of `program` in frame dumps: user data, table bases and table entries."""
    out = []
    for path in sorted(glob.glob(os.path.join(capture, "frame-*-ops.txt"))):
        cur = None
        for raw in open(path):
            if re.match(r"\d+ ", raw):
                if cur is not None:
                    lines_rec = cur
                    if f"[compute {program}]" in lines_rec:
                        out.append(_parse_dump_line(lines_rec))
                cur = raw.rstrip("\n")
            elif cur is not None:
                cur += " " + raw.strip()
        if cur is not None and f"[compute {program}]" in cur:
            out.append(_parse_dump_line(cur))
    return out


def _parse_dump_line(line):
    g = re.search(r"dispatch (\d+)x(\d+)x(\d+)", line)
    user, bases = {}, {}
    # Newer dumps tag table user dwords with @s<slot>T; older dumps omit @s<slot>T.
    tagged = re.findall(r" u(\d+)=(0x[0-9a-f]+)@s(\d+)(T?)", line)
    if tagged:
        for i, v, s, is_t in tagged:
            user[int(i)] = int(v, 16)
            if is_t:
                bases[int(s)] = int(v, 16) // 32
    else:
        for i, v in re.findall(r" u(\d+)=(0x[0-9a-f]+)", line):
            user[int(i)] = int(v, 16)
    ents = []
    for cls, table, dwords, desc in re.findall(r'"\w+ (\w+) s(\d+)\+(\d+): ([^"]*)"', line):
        ents.append({"class": cls, "table": int(table), "entry": int(dwords) // 8, "desc": desc})
    if not bases and len(user) == 1:
        tables = {x["table"] for x in ents}
        if len(tables) == 1:
            bases[next(iter(tables))] = next(iter(user.values())) // 32
    return {"groups": tuple(map(int, g.groups())), "user": user, "bases": bases, "entries": ents}


ANY = False


def main():
    global ANY
    args = sys.argv[1:]
    if args and args[0] == "--all":
        ANY = True
        args = args[1:]
    capture, program, emit_log, skel_path, sig_path, outdir = args[:6]
    rec = glob.glob(os.path.join(capture, "record-toggle-*"))
    if not rec:
        sys.exit("no recording (record-toggle-*) in the capture")
    folder = rec[0]
    table = packs(folder)
    modules = {l.split()[0] for l in open(emit_log) if f" c={program}" in l and " ok " in l}
    if len(modules) != 1:
        sys.exit(f"program {program}: {len(modules)} modules in emit.log")
    module = modules.pop()
    skel = None
    with open(skel_path, "rb") as f:
        for line in f:
            line = line.rstrip(b"\n")
            if fnv(line) == int(module, 16):
                skel = line
                break
    sig = next((l.split(" ", 1)[1].rstrip("\n") for l in open(sig_path) if l.startswith(module + " ")), None)
    if skel is None or sig is None:
        sys.exit(f"module {module}: skeleton or signature line not found")
    # Shared copies for large views deduped once per frame and address in packs.txt.
    shared_copies, frame = {}, None
    for line in open(os.path.join(folder, "index.txt")):
        if line.startswith("exec "):
            frame = int(line.split()[3])
        elif line.startswith("  constants place ") and frame is not None:
            m = CONST.match(line.rstrip("\n"))
            if m and m["card"] in table and int(m["bytes"]) > 1 << 20:
                shared_copies.setdefault((frame, int(m["address"], 16)), m["card"])
    dumps = dumped(capture, program)
    made, written = 0, {}
    for e in records(folder, program):
        # Per-execution user data when the probe logged it on the exec line.
        euser, ebases = None, None
        mu = re.search(r" user \[(.*?) \]", e["tail"])
        if mu:
            euser, ebases = {}, {}
            for i, v, sl, is_t in re.findall(r"\w+:u(\d+)=(0x[0-9a-f]+)@s(\d+)(T?)", mu[1]):
                euser[int(i)] = int(v, 16)
                if is_t:
                    ebases[int(sl)] = int(v, 16) // 32
        if euser is None:
            # The frame dump's line for this execution: same groups, and every
            # texture and constant block the recorder copied named in it.
            def matches(d):
                if d["groups"] != e["groups"]:
                    return False
                for c in e["copies"]:
                    if not any(x["table"] == c["slot"] and x["entry"] == c["entry"] and f"of {c['resource']:#x}" in x["desc"] for x in d["entries"]):
                        return False
                for c in e["consts"]:
                    if c["root"] is not None or c["slot"] == HEAP_SLOT:
                        continue
                    if not c["is_buf"]:
                        if not any(x["table"] == c["slot"] and x["entry"] == c["entry"] and f"Constant({c['address']:#x}," in x["desc"] for x in d["entries"]):
                            return False
                return True
            hits = [d for d in dumps if matches(d)]
            if len(hits) != 1 and ANY:
                hits = [d for d in dumps if d["groups"] == e["groups"]][:1]
            if len(hits) != 1:
                continue
            d = hits[0]
            euser, ebases = d["user"], d["bases"]
            if not ebases:
                print(f"exec {e['id']}: could not determine table base from frame dump, left out")
                continue
        case = os.path.join(outdir, f"{program}-e{e['id']}")
        files = {}
        lines = [f"program {program}", f"module {module}", "groups {} {} {}".format(*e["groups"])]
        lines += [f"user {i} {v:#x}" for i, v in sorted(euser.items())]
        ok, why = True, "a texture or buffer view the case cannot hold"
        for slot, k in sorted({(c["slot"], c["entry"]) for c in e["copies"]}):
            pair = {c["role"]: c for c in e["copies"] if c["slot"] == slot and c["entry"] == k}
            c = pair.get("out") or pair.get("in")
            base = ebases.get(slot)
            if base is None:
                ok, why = False, f"texture t{slot}+{k}: no table user dword for slot {slot}"
                break
            if any(not p["file"] for p in pair.values()):
                ok, why = False, f"texture t{slot}+{k}: missing copy file"
                break
            w, h, depth = c["size"]
            h_rows = (h + 3) // 4 if c["format"] in BC_FORMATS else h
            if c["rows"] != h_rows * depth:
                ok, why = False, f"{c['file']}: {c['rows']} rows of a {w}x{h}x{depth} copy"
                break
            n = c["pitch"] * h_rows * depth
            tag = f"{slot}-{k}" if len(ebases) > 1 else f"{k}"
            for role in pair:
                raw = read_named(folder, table, pair[role]["file"])
                raw += bytes(n - len(raw)) if len(raw) < n else b""
                files[f"{role}-{tag}.bin"] = raw[:n]
            tail = "" if depth == 1 else f" layers {depth}" if c["array"] else f" depth {depth}"
            if "out" in pair and "in" in pair:
                lines.append(f"image {base + k} {c['format']} {w} {h} {c['pitch']} in-{tag}.bin out-{tag}.bin{tail}")
            elif "in" in pair and c["kind"] == "srv":
                lines.append(f"texture {base + k} {c['format']} {w} {h} {c['pitch']} in-{tag}.bin{tail}")
            else:
                ok, why = False, f"texture t{slot}+{k}: unexpected roles {sorted(pair)} kind {c['kind']}"
                break
        for c in e["consts"] if ok else []:
            src = c["card"]
            if c["bytes"] < c["view"] and c["root"] is None and c["slot"] == HEAP_SLOT:
                print(f"exec {e['id']}: note: heap slot {c['entry']}: {c['bytes']} of the view's {c['view']} bytes copied")
            elif c["bytes"] < c["view"] and c["root"] is None:
                ok, why = False, f"constants t{c['slot']}+{c['entry']}: {c['bytes']} of the view's {c['view']} bytes copied"
                break
            if src == "-":
                place = f"root{c['root']}" if c["root"] is not None else f"t{c['slot']}"
                ok, why = False, f"constants {place}: no card copy ({c['why'] or '?'})"
                break
            src = src if src in table else shared_copies.get((e["frame"], c["address"]), src)
            if src not in table:
                place = f"root{c['root']}" if c["root"] is not None else f"t{c['slot']}+{c['entry']}"
                ok, why = False, f"constants {place}: its copy is not in the packs"
                break
            if c["root"] is not None:
                name = f"root-{c['root']}.bin"
                files[name] = ("copy", src)
                lines.append(f"root t{c['root']} {name}")
                continue
            if c["slot"] == HEAP_SLOT:
                name = f"heap-{c['entry']}.bin"
                files[name] = ("copy", src)
                lines.append(f"tbuf {c['entry']} {c['fmt'] or 0} {name}")
                continue
            base = ebases.get(c["slot"])
            if base is None:
                ok, why = False, f"constants t{c['slot']}+{c['entry']}: no table user dword for slot {c['slot']}"
                break
            tag = f"{c['slot']}-{c['entry']}" if len(ebases) > 1 else f"{c['entry']}"
            name = f"const-{tag}.bin"
            files[name] = ("copy", src)
            if c["is_buf"] and c["fmt"]:
                lines.append(f"buf {base + c['entry']} {c['fmt']} {name}")
            else:
                lines.append(f"raw {base + c['entry']} {name}")
        if not ok:
            print(f"exec {e['id']}: {why}")
            continue
        os.makedirs(case, exist_ok=True)
        for name, data in files.items():
            path = os.path.join(case, name)
            if isinstance(data, tuple):
                src = data[1]
                if src in written and os.path.exists(written[src]):
                    if os.path.exists(path):
                        os.remove(path)
                    os.link(written[src], path)
                    continue
                data = read_named(folder, table, src)
                written[src] = path
            open(path, "wb").write(data)
        open(os.path.join(case, "case.txt"), "w").write("\n".join(lines) + "\n")
        open(os.path.join(case, "skeleton.txt"), "wb").write(skel + b"\n")
        open(os.path.join(case, "sig.txt"), "w").write(sig + "\n")
        made += 1
        print(case)
    print(f"{made} case(s)")


if __name__ == "__main__":
    main()
