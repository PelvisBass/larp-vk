#!/usr/bin/env python3
"""Summarise the probe's `larpvk_probe` xmem lines from a game log (S5 §3.3, A8).

Reports the reservations (XMemVirtualAlloc), how much is mapped with physical
pages, and whether any physical page is mapped at two virtual places at once
(aliasing), which design A must reproduce with Vulkan sparse or placed memory.
Only counts and sizes are printed: nothing from the game itself.

    xmem_report.py <game log with ANSI codes stripped>
"""
import collections
import re
import sys

PAGE = 0x10000  # 64 KiB console pages; page numbers in the log are in 4 KiB units

alloc_re = re.compile(r"xmem alloc base=(\S+) size=(\S+) kind=(\S+) flags=(\S+) protect=(\S+) at=(\S+)")
map_re = re.compile(r"xmem map address=(\S+) n=(\d+) clear=(\w+) runs:(.*)")


def main(path):
    allocs = []
    # virtual page (64 KiB index) -> physical page (4 KiB units)
    v2p = {}
    p2v = collections.defaultdict(set)
    maps = clears = 0
    peak_alias = 0
    alias_events = 0
    for line in open(path, errors="replace"):
        m = alloc_re.search(line)
        if m:
            allocs.append(tuple(int(x, 16) for x in m.groups()))
            continue
        m = map_re.search(line)
        if not m:
            continue
        maps += 1
        base, n, clear = int(m[1], 16), int(m[2]), m[3] == "true"
        vpages = [base // PAGE + i for i in range(n)]
        for v in vpages:  # remap or clear: drop the old link first
            old = v2p.pop(v, None)
            if old is not None:
                p2v[old].discard(v)
        if clear:
            clears += 1
            continue
        phys = []
        for run in m[4].split():
            start, count = run.split("+")
            phys += [int(start, 16) + 0x10 * i for i in range(int(count))]
        for v, p in zip(vpages, phys):
            v2p[v] = p
            p2v[p].add(v)
            if len(p2v[p]) > 1:
                alias_events += 1
        aliased = sum(1 for s in p2v.values() if len(s) > 1)
        peak_alias = max(peak_alias, aliased)

    print(f"reservations: {len(allocs)}")
    by = collections.Counter()
    for base, size, kind, flags, protect, at in allocs:
        by[(kind, flags, protect)] += size
    for (kind, flags, protect), size in by.most_common():
        print(f"  kind={kind:#x} flags={flags:#x} protect={protect:#x}: {size / 2**30:.2f} GiB")
    print(f"total reserved: {sum(a[1] for a in allocs) / 2**30:.2f} GiB")
    print(f"map calls: {maps} ({clears} unmaps)")
    print(f"mapped at the end: {len(v2p) * PAGE / 2**30:.2f} GiB in {len(v2p)} pages")
    print(f"aliasing: {alias_events} mappings put a page at a second place; "
          f"peak {peak_alias} physical pages mapped twice or more")


if __name__ == "__main__":
    main(sys.argv[1])
