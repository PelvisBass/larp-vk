# Design A-W at title scale: 8 GiB in 256 MiB blocks (2026-12-08)

RTX 5070, NVIDIA 620.85.02, 30 GiB RAM. `larpvk_rig alias-scale`: blocks of shared memory, imported (pinned), with the second view placed at the GPU address, until 32 blocks (8 GiB) have landed. A block whose second view does not land is kept aside, so the driver hands out a new address; at most 48 attempts. The first views (CPU-only handles) are placed from 2^44 up, out of the GPU's address window. Then a round trip on the last landed block and the GPU read bandwidth of imported memory.

A first run that left the first views wherever the OS put them landed 1 of 32 under Proton Experimental and 6 of 32 under GE-Proton: the first views took the low addresses the GPU hands out next.

## Native Linux (validation on)
```
device: NVIDIA GeForce RTX 5070

| block | GPU address | bits | second view |
|---|---|---|---|
| 0 | 0x0004f60000 | 27 | landed |
| 1 | 0x0014f60000 | 29 | landed |
| 2 | 0x0024f60000 | 30 | landed |
| 31 | 0x022b400000 | 34 | landed |

blocks made: 32 (256 MiB each); second views landed: 32 (needed 32); kept aside: 0
GPU address range: 0x4f60000 .. 0x23b400000 (34 bits)
round trip through block 31's shared address: 0/33554432 wrong
GPU read of imported host memory: best 55.3 GB/s, median 55.3 GB/s
```

## wine-11.23, Windows build
```
device: NVIDIA GeForce RTX 5070

| block | GPU address | bits | second view |
|---|---|---|---|
| 0 | 0x0004f60000 | 27 | landed |
| 1 | 0x0014f60000 | 29 | landed |
| 2 | 0x0024f60000 | 30 | landed |
| 7 | 0x0074f60000 | 31 | FAILED (kept aside) |
| 32 | 0x023b400000 | 34 | landed |

blocks made: 33 (256 MiB each); second views landed: 32 (needed 32); kept aside: 1
GPU address range: 0x4f60000 .. 0x24b400000 (34 bits)
round trip through block 32's shared address: 0/33554432 wrong
GPU read of imported host memory: best 55.3 GB/s, median 55.3 GB/s
```

## wine-11.0 (Staging), Windows build
```
ntsync: up and running.
device: NVIDIA GeForce RTX 5070

| block | GPU address | bits | second view |
|---|---|---|---|
| 0 | 0x0004f60000 | 27 | landed |
| 1 | 0x0014f60000 | 29 | landed |
| 2 | 0x0024f60000 | 30 | landed |
| 7 | 0x0074f60000 | 31 | FAILED (kept aside) |
| 32 | 0x023b400000 | 34 | landed |

blocks made: 33 (256 MiB each); second views landed: 32 (needed 32); kept aside: 1
GPU address range: 0x4f60000 .. 0x24b400000 (34 bits)
round trip through block 32's shared address: 0/33554432 wrong
GPU read of imported host memory: best 55.3 GB/s, median 55.2 GB/s
```

## wine-11.0, Windows build
```
ntsync: up and running.
device: NVIDIA GeForce RTX 5070

| block | GPU address | bits | second view |
|---|---|---|---|
| 0 | 0x0004f60000 | 27 | landed |
| 1 | 0x0014f60000 | 29 | landed |
| 2 | 0x0024f60000 | 30 | landed |
| 7 | 0x0074f60000 | 31 | FAILED (kept aside) |
| 16 | 0x013b400000 | 33 | FAILED (kept aside) |
| 33 | 0x024b400000 | 34 | landed |

blocks made: 34 (256 MiB each); second views landed: 32 (needed 32); kept aside: 2
GPU address range: 0x4f60000 .. 0x25b400000 (34 bits)
round trip through block 33's shared address: 0/33554432 wrong
GPU read of imported host memory: best 55.3 GB/s, median 55.3 GB/s
```
