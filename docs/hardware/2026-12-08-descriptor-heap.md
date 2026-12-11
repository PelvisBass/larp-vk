# Descriptor heap with console slot indices (2026-12-08)

`larpvk_rig heap`: a VK_EXT_descriptor_heap resource heap with as many slots as the device allows (cap 2^21), stride = image descriptor size. Storage-buffer descriptors written at slots 1000 and (last − 2). A compute shader built with spirv-emit reads one and writes the other through `ResourceHeapEXT` + `OpBufferPointerEXT`, with the stride from `OpConstantSizeOfEXT` and the slot numbers from push data (`vkCmdPushDataEXT`).

## RTX 5070, native (validation on)
```
device: NVIDIA GeForce RTX 5070

image 32 B, buffer 16 B, sampler 32 B; resource heap max 33554432 B, reserved 96768 B, alignment 64; push data 256 B
heap of 1045552 slots × 32 B; slots 1000 -> 1045549 from push data: 0/65536 wrong, 0.7 us
```

## lavapipe (validation on)
```
device: llvmpipe (LLVM 23.1.5, 256 bits)

image 64 B, buffer 16 B, sampler 32 B; resource heap max 16585461760 B, reserved 0 B, alignment 4; push data 256 B
heap of 2097152 slots × 64 B; slots 1000 -> 2097149 from push data: 0/65536 wrong, 545.2 us
```

## RTX 5070, wine-11.23, Windows build
```
device: NVIDIA GeForce RTX 5070

image 32 B, buffer 16 B, sampler 32 B; resource heap max 33554432 B, reserved 96768 B, alignment 64; push data 256 B
heap of 1045552 slots × 32 B; slots 1000 -> 1045549 from push data: 0/65536 wrong, 0.8 us
```

## RTX 5070, wine-11.0 (Staging), Windows build
```
device: NVIDIA GeForce RTX 5070

image 32 B, buffer 16 B, sampler 32 B; resource heap max 33554432 B, reserved 96768 B, alignment 64; push data 256 B
heap of 1045552 slots × 32 B; slots 1000 -> 1045549 from push data: 0/65536 wrong, 0.8 us
```

## RTX 5070, wine-11.0, Windows build
```
device: NVIDIA GeForce RTX 5070

image 32 B, buffer 16 B, sampler 32 B; resource heap max 33554432 B, reserved 96768 B, alignment 64; push data 256 B
heap of 1045552 slots × 32 B; slots 1000 -> 1045549 from push data: 0/65536 wrong, 0.8 us
```
