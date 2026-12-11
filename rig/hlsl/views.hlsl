// Images, samplers and null views through descriptor heaps (S1), in the
// style of the fork's replacement-shader contract (shaders/replace/README.md):
// user data in b0 space0, an immediate (static) sampler in s0 space0, every
// other view taken from the heaps by slot number. Written for larp-vk.
cbuffer UserData : register(b0, space0) { uint4 ud[2]; };
// The layer's table lists (one identity list, null past the heap).
ByteAddressBuffer table_lists : register(t252, space1);
SamplerState immediate : register(s0, space0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint image_slot = ud[0].x, sampler_slot = ud[0].y, out_slot = ud[0].z, null_image = ud[0].w;
    const uint wild_slot = ud[1].x, null_slot = ud[1].y;

    // A view table read the fork's way: the image is descriptor 2 (byte 64)
    // of a table at title slot image_slot - 2, user data 32 x that slot.
    const uint table_ud = ud[1].z, far_table_ud = ud[1].w;
    const uint listed = min(table_lists.Load(((table_ud + 64) >> 5) << 2), null_slot);
    const uint far = min(table_lists.Load(((far_table_ud + 0) >> 5) << 2), null_slot);
    Texture2D<float4> t = ResourceDescriptorHeap[listed];
    SamplerState s = SamplerDescriptorHeap[sampler_slot];
    RWByteAddressBuffer o = ResourceDescriptorHeap[out_slot];
    const float2 uv = (float2(id.xy) + 0.5) / 16.0;

    // At texel corners nearest and linear filtering differ, so each
    // sampler is identified by its result.
    const float2 corner = float2(id.xy) / 16.0;
    const float4 a = t.SampleLevel(s, corner, 0);         // heap sampler: nearest, clamp
    const float4 b = t.SampleLevel(immediate, corner, 0); // embedded sampler: linear, repeat
    const float4 c = t.Load(int3(id.xy, 0));          // typed load
    Texture2D<float4> nt = ResourceDescriptorHeap[null_image];
    const float4 d = nt.SampleLevel(s, uv, 0);        // null image
    // The fork's clamp: a slot past the title's range reads the null slot.
    // A table past the heap's end lists the null slot.
    ByteAddressBuffer nb = ResourceDescriptorHeap[min(wild_slot, null_slot)];
    ByteAddressBuffer fb = ResourceDescriptorHeap[far];
    const uint e = nb.Load(id.x * 4) | fb.Load(id.x * 4) | (far == null_slot ? 0u : 1u) |
                   (listed == image_slot ? 0u : 2u);

    const uint i = id.y * 16 + id.x;
    o.Store4(i * 32, asuint(float4(a.x, a.y, b.z, c.w)));
    o.Store4(i * 32 + 16, uint4(asuint(d.x), asuint(d.w), e, 0xC0FFEEu));
}
