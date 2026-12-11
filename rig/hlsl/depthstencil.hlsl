// Depth and stencil views of one depth-stencil image, read the D3D way:
// the stencil view's value in G (larpvk::translate::srv_view swizzles
// Vulkan's stencil, which arrives in R). Written for larp-vk.
cbuffer UserData : register(b0, space0) { uint4 ud; };

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    Texture2D<float> depth = ResourceDescriptorHeap[ud.x];
    Texture2D<uint2> stencil = ResourceDescriptorHeap[ud.y];
    RWByteAddressBuffer o = ResourceDescriptorHeap[ud.z];
    const uint2 s = stencil.Load(int3(id.xy, 0));
    o.Store4((id.y * 16 + id.x) * 16, uint4(asuint(depth.Load(int3(id.xy, 0))), s.y, s.x, 0xC0FFEEu));
}
