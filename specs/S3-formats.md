# S3. Formats → `VkFormat`

**Console:** a resource or view names a `DXGI_FORMAT` value, including
the console-only values 116-120 and 189-191.
**Vulkan:** `larpvk::translate::format()` (`libs/vktranslate`), one
table entry per value: the Vulkan format with the same bits in the same
places, the bytes per texel (or per 4×4 block), how the channels read,
and any view swizzle needed.
**Evidence:** `vktranslate_tests` (Format.*), and `larpvk_rig formats`
on the RTX 5070 (below).
**Status:** table `verified` against the fork's sizes (all values) and
integer flags; 189-191 `open`;
device support `verified` on NVIDIA only.

## 1. Rules

- **Bit order.** DXGI names channels from bit 0 up. Vulkan's packed
  formats name them from the top bit down. So DXGI B5G6R5 is Vulkan
  `R5G6B5_UNORM_PACK16`, B5G5R5A1 is `A1R5G5B5`, B4G4R4A4 is `A4R4G4B4`,
  R10G10B10A2 is `A2B10G10R10`.
- **X channels** (B8G8R8X8, 88 and 93): the BGRA format with alpha
  swizzled to 1.
- **Typeless families** map to one member. The image is created with
  `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`, and views name their own
  format.
- **Depth families**: the typeless value and its depth and stencil views
  all map to the depth format. A view reads one aspect: R24_UNORM_X8 and
  R32_FLOAT_X8X24 read depth, X24_G8_UINT and X32_G8X24_UINT read
  stencil.
- **No Vulkan format**: R1 (66), R8G8_B8G8 and G8R8_G8B8 (68, 69: Vulkan's
  4:2:2 formats order the channels differently, and the RTX 5070 supports
  neither), R10G10B10_XR_BIAS_A2 (89), the video and palette formats
  (100-114), and the console's 7e3 and 6e4 float colour (116, 117). The
  fork has no host mapping for these either.
- **Console reuses of PC numbers (open).** On PC, 189 and 190 are opaque
  sampler-feedback formats and 191 is the 16-bit A4B4G4R4 (Windows SDK
  `dxgiformat.h`). The fork's notes give the console's meanings: 189
  signed 10-bit colour, 190 two 4-bit channels (bit order not stated),
  191 "24/8 colour" at 4 bytes. The table keeps the sizes and maps none
  of them until a title's use shows the layout.
- **The `t255` integer flags** of the replacement shaders
  (`view_kind_bits`): bit 31 for UINT, bits 31 and 30 for SINT. These
  match the fork's list for all 21 colour formats.

## 2. On the RTX 5070

`larpvk_rig formats`, 2026-12-09 (driver as in `docs/hardware/`):

| Formats | Problem | Answer |
|---|---|---|
| R32G32B32 (5-8) | Not an image format, only a texel buffer | As on D3D12: buffers only |
| R8G8_B8G8, G8R8_G8B8 (68, 69) | No features (as `B8G8R8G8_422` / `G8B8G8R8_422`) | Not mapped; decode in the shader if the title uses them |
| D16_UNORM_S8_UINT (118-120) | Unsupported | `D24_UNORM_S8_UINT` holds every value (the fork does the same) |
| R9G9B9E5 (67) | Sampled only | Targets: `R16G16B16A16_SFLOAT`, which holds every value |
| B4G4R4A4 (115) | Sampled only | Targets: `R8G8B8A8_UNORM`, which holds every 4-bit level |
| B5G5R5A1 (86) | **Colour target works**, storage image does not | Stand-in only for storage writes. Under D3D12 the fork needs it for every render target |
| sRGB formats | No storage image | As on every Vulkan driver: write through a UNORM view |

`target_stand_in()` gives these stand-ins. Whether a device refuses the
original is the host's question (`vkGetPhysicalDeviceFormatProperties2`),
not the table's.

## 3. Images and views

`larpvk::translate::image_for`, `srv_view` and `uav_view`
(`libs/vktranslate/src/view.cpp`) take the resource description and the
D3D12 view description. Both description layouts are from the Windows
SDK's `d3d12.h`. SRV: format, dimension, component mapping, padding,
then the union at dword 4. UAV: format, dimension, then the union at
dword 2. Both are 10 dwords, the size the fork's `create_srv` and
`create_uav` read.

- **A view's Vulkan format depends on the resource, not just the view's
  DXGI value.** A depth-capable resource (`ALLOW_DEPTH_STENCIL`) of
  R32_TYPELESS, R16_TYPELESS, R24G8_TYPELESS or R32G8X24_TYPELESS is
  created in the depth format: `D32_SFLOAT`, `D16_UNORM`, `D24_UNORM_S8_UINT`
  or `D32_SFLOAT_S8_UINT`. Its shader views are depth- or stencil-aspect
  views of that format. R32_FLOAT, R16_UNORM, R24_UNORM_X8 and
  R32_FLOAT_X8X24 read depth. X24_G8_UINT and X32_G8X24_UINT read
  stencil, which D3D returns in **G**, so the view swizzles Vulkan's R
  into G. Without the depth flag, the same typeless resource is a colour
  image.
- **`MUTABLE_FORMAT` only for typeless colour families.** D3D12 allows
  no other casts without castable-format lists, and the flag can cost
  compression.
- **Each view carries its own usage** (`VkImageViewUsageCreateInfo`):
  sampled for SRVs, storage for UAVs. Otherwise a view inherits every
  usage of its image, and a typeless family with unordered access has
  members (sRGB) that cannot be storage images. Validation caught this.
- `Shader4ComponentMapping` becomes the view's component swizzle,
  composed with the format's own swizzle (X channels read 1).
- 2D textures with 6 or more layers are created `CUBE_COMPATIBLE`, since
  D3D12 lets any of them be viewed as a cube.
- A 3D UAV of part of the depth needs `VK_EXT_image_sliced_view_of_3d`
  (flagged as `sliced`). `ResourceMinLODClamp` needs
  `VK_EXT_image_view_min_lod` (`min_lod`).
- Buffer views are not image views and are not covered here.

**Verified** with `larpvk_rig imageviews` on the RTX 5070, lavapipe and
under Wine:
- 84 images (88 on lavapipe): every mapped format as a 64×64, 7-mip,
  6-layer texture with render-target and unordered access where the
  device allows them, plus the four depth families and a volume;
- 511 views written through `vkWriteResourceDescriptorsEXT`, validation
  clean;
- a D24S8 image cleared to depth 0.75 and stencil 42, read through its
  R24_UNORM_X8 and X24_G8_UINT views: correct on all 256 texels, with
  stencil in G and R reading 0.

## 4. Open

- Which formats the title actually creates (from a run of the fork).
- Copies between a stand-in target and a texture in the original format
  need a conversion. The fork skips them (`resource.rs`, `stands_in`).
- Formats of typed buffer views read by GFX10 buffer loads with format
  conversion belong to S6.
