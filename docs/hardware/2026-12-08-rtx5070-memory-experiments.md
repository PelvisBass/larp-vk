# Rig memory experiments: RTX 5070 (2026-12-08)

CachyOS, Linux 7.3.7, NVIDIA 620.85.02, PCIe 5.0 x16 (32 GT/s), Ryzen 5 9600X, ReBAR on.
Generated with `larpvk_rig addresses|placed|bandwidth|cpu` at commit after 49c882e.

```
device: NVIDIA GeForce RTX 5070

| memory | size | device address | bits | < 2^40 |
|---|---|---|---|---|
| vram (device-local only) | 64 KiB | 0x0000000004f60000 | 27 | yes |
| vram (device-local only) | 1024 KiB | 0x0000000004f70000 | 27 | yes |
| vram (device-local only) | 65536 KiB | 0x0000000005070000 | 27 | yes |
| vram (device-local only) | 524288 KiB | 0x0000000009070000 | 28 | yes |
| rebar (device-local + host-visible) | 64 KiB | 0x0000000004f60000 | 27 | yes |
| rebar (device-local + host-visible) | 1024 KiB | 0x0000000004f70000 | 27 | yes |
| rebar (device-local + host-visible) | 65536 KiB | 0x0000000005070000 | 27 | yes |
| rebar (device-local + host-visible) | 524288 KiB | 0x0000000009070000 | 28 | yes |
| sysmem cached (host-visible + cached) | 64 KiB | 0x0000000004f60000 | 27 | yes |
| sysmem cached (host-visible + cached) | 1024 KiB | 0x0000000004f70000 | 27 | yes |
| sysmem cached (host-visible + cached) | 65536 KiB | 0x0000000005070000 | 27 | yes |
| sysmem cached (host-visible + cached) | 524288 KiB | 0x0000000009070000 | 28 | yes |
| sysmem uncached (host-visible, write-combined) | 64 KiB | 0x0000000004f60000 | 27 | yes |
| sysmem uncached (host-visible, write-combined) | 1024 KiB | 0x0000000004f70000 | 27 | yes |
| sysmem uncached (host-visible, write-combined) | 65536 KiB | 0x0000000005070000 | 27 | yes |
| sysmem uncached (host-visible, write-combined) | 524288 KiB | 0x0000000009070000 | 28 | yes |

device: NVIDIA GeForce RTX 5070

minPlacedMemoryMapAlignment: 4096

rebar (device-local + host-visible) (type 4): device address 0x4f60000
  reserve: ok
  placed map: ok, CPU pointer == GPU address
  shared-address round trip: 0/1048576 wrong
  unmap keeping reservation: ok

sysmem cached (host-visible + cached) (type 3): device address 0x4f60000
  reserve: ok
  placed map: ok, CPU pointer == GPU address
  shared-address round trip: 0/1048576 wrong
  unmap keeping reservation: ok

sysmem uncached (host-visible, write-combined) (type 2): device address 0x4f60000
  reserve: ok
  placed map: ok, CPU pointer == GPU address
  shared-address round trip: 0/1048576 wrong
  unmap keeping reservation: ok

device: NVIDIA GeForce RTX 5070

| memory | type | flags | best GB/s | median GB/s |
|---|---|---|---|---|
| vram (device-local only) | 1 | DEVICE_LOCAL | 669.4 | 669.2 |
| rebar (device-local + host-visible) | 4 | DEVICE_LOCAL|HOST_VISIBLE|HOST_COHERENT | 667.9 | 665.8 |
| sysmem cached (host-visible + cached) | 3 | HOST_VISIBLE|HOST_COHERENT|HOST_CACHED | 55.3 | 55.3 |
| sysmem uncached (host-visible, write-combined) | 2 | HOST_VISIBLE|HOST_COHERENT | 55.3 | 55.3 |

device: NVIDIA GeForce RTX 5070

| memory | CPU write GB/s | CPU read GB/s |
|---|---|---|
| rebar (device-local + host-visible) | 22.43 | 0.015 |
| sysmem cached (host-visible + cached) | 21.21 | 20.334 |
| sysmem uncached (host-visible, write-combined) | 22.68 | 0.099 |
```

## Erratum (later the same day)

The `read_sum` shader used by `bandwidth` had a structural error that
validation reports: `OpLoopMerge` was not directly before the header's
branch. Fixed in `rig/shaders.cpp`. A rerun with `--validate` is clean,
and the numbers are unchanged (VRAM 668.7, ReBAR 667.1, system cached
55.3, system uncached 55.3 GB/s).
