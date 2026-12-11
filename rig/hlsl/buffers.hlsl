// Buffer views from title descriptions (larpvk::translate::srv_buffer):
// a typed view that begins on an element, not 16 bytes, and a structured
// view begun at the 16 bytes below its start, read with its shift (the
// t253 dword, passed here in user data). Written for larp-vk.
cbuffer UserData : register(b0, space0) { uint4 ud; };

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    Buffer<uint4> typed = ResourceDescriptorHeap[ud.x];
    ByteAddressBuffer structured = ResourceDescriptorHeap[ud.y];
    RWByteAddressBuffer o = ResourceDescriptorHeap[ud.w];
    const uint shift = ud.z, i = id.x;
    const uint4 t = typed[i];
    const uint3 s = structured.Load3(shift + i * 12);
    o.Store4(i * 32, t);
    o.Store4(i * 32 + 16, uint4(s, 0xC0FFEEu));
}
