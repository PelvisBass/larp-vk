// SPDX-License-Identifier: GPL-3.0-or-later
// The fork's replacement-shader binding contract (larp shaders/replace/README.md),
// reduced to a checkable program: user data in b0 space0, the layer's table
// lists (t252) and view shifts (t253) in space1, views through
// ResourceDescriptorHeap. Written here; no fork code.
//
// table_lists word 0: source slot, word 1: destination slot.
// out[i] = in[i + shift(src) / 4] * ud[0].x + ud[4].w
// 80 bytes of user data, the most any replacement declares, so the
// layer's addresses must land after it (push offsets 80 and 88).
cbuffer UserData : register(b0, space0) { uint4 ud[5]; };
ByteAddressBuffer table_lists : register(t252, space1);
ByteAddressBuffer view_shifts : register(t253, space1);

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    uint src = table_lists.Load(0);
    uint dst = table_lists.Load(4);
    uint shift = view_shifts.Load(src * 4);
    ByteAddressBuffer a = ResourceDescriptorHeap[src];
    RWByteAddressBuffer o = ResourceDescriptorHeap[dst];
    o.Store(i * 4, a.Load(i * 4 + shift) * ud[0].x + ud[4].w);
}
