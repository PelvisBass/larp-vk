// Signed remainder and division as DXC emits them (OpSRem, OpSDiv on int),
// for `larpvk_rig llvmops`: a check of the driver independent of our
// emitter. Push data: source and destination addresses. Written for larp-vk.
struct P { uint64_t src; uint64_t dst; };
[[vk::push_constant]] P p;
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint i = id.x;
    const int a = vk::RawBufferLoad<int>(p.src + 8 * i), b = vk::RawBufferLoad<int>(p.src + 8 * i + 4);
    vk::RawBufferStore<int>(p.dst + 8 * i, a % b);
    vk::RawBufferStore<int>(p.dst + 8 * i + 4, a / b);
}
