// GPU detile of one subresource of a GFX10 texture held in title memory,
// read by device address (S5 §3.5: the one copy design A keeps). The
// addressing is libs/texlayout's Layout::offset, with the swizzle table's
// per-axis byte offsets in a buffer. One thread per element; the output is
// linear rows of whole 32-bit words: elements of 4 bytes and more as they
// are, 1- and 2-byte elements widened to one word each. With `packed`, 1-
// and 2-byte elements are packed four or two to a word instead (rows of
// `row_words` words): the layout vkCmdCopyBufferToImage takes. Written for
// larp-vk.
struct P {
    uint64_t tiled;        // the texture's first byte
    uint64_t dst;          // output (linear rows)
    uint64_t axes;         // uint[]: axis 0, then axis 1 at axis1, axis 2 at axis2
    uint64_t slice_stride; // bytes between slices (thick: one slab of the mip)
    uint64_t mip_offset;   // Mip::offset
    uint width, height, depth;
    uint pitch;            // Mip::pitch (elements)
    uint bw_l2, bh_l2, bz_l2, align_l2;
    uint tail_x, tail_y, tail_z;
    uint axis1, axis2;
    uint element_bytes;
    uint is_linear;
    uint first_slice;      // array slice (thin) for 2D arrays; 0 for 3D
    uint packed;           // 1- and 2-byte elements packed (thread x = one word)
    uint row_words;        // packed: words per output row
};
[[vk::push_constant]] P p;

uint64_t element_offset(uint x, uint y, uint z) {
    const uint slice = (z >> p.bz_l2) + p.first_slice;
    const uint zin = z & ((1u << p.bz_l2) - 1u);
    const uint64_t base = p.mip_offset + uint64_t(slice) * p.slice_stride;
    if (p.is_linear != 0)
        return base + (uint64_t(y) * p.pitch + x) * p.element_bytes;
    const uint tx = x + p.tail_x, ty = y + p.tail_y, tz = zin + p.tail_z;
    const uint a0 = vk::RawBufferLoad<uint>(p.axes + 4 * (tx & ((1u << p.bw_l2) - 1u)));
    const uint a1 = vk::RawBufferLoad<uint>(p.axes + 4 * (p.axis1 + (ty & ((1u << p.bh_l2) - 1u))));
    const uint a2 = vk::RawBufferLoad<uint>(p.axes + 4 * (p.axis2 + tz));
    const uint64_t blocks = uint64_t(ty >> p.bh_l2) * uint64_t(p.pitch >> p.bw_l2);
    const uint64_t row = (blocks << p.align_l2) + uint64_t(a1 | a2);
    const uint64_t column = (uint64_t(tx >> p.bw_l2) << p.align_l2) + uint64_t(a0);
    return base + row + column;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (p.packed != 0 && p.element_bytes < 4) {
        const uint k = 4u / p.element_bytes;
        if (id.x >= p.row_words || id.y >= p.height || id.z >= p.depth) return;
        const uint mask = p.element_bytes == 1 ? 0xffu : 0xffffu;
        uint word = 0;
        for (uint i = 0; i < k; ++i) {
            const uint x = id.x * k + i;
            if (x >= p.width) break;
            const uint64_t at = p.tiled + element_offset(x, id.y, id.z);
            const uint v = (vk::RawBufferLoad<uint>(at & ~uint64_t(3)) >> (uint(at & 3) * 8u)) & mask;
            word |= v << (i * p.element_bytes * 8u);
        }
        vk::RawBufferStore<uint>(p.dst + 4 * (uint64_t(id.z * p.height + id.y) * p.row_words + id.x), word);
        return;
    }
    if (id.x >= p.width || id.y >= p.height || id.z >= p.depth) return;
    const uint64_t at = p.tiled + element_offset(id.x, id.y, id.z);
    const uint words = max(p.element_bytes / 4u, 1u);
    const uint64_t to = p.dst + 4 * (uint64_t((id.z * p.height + id.y) * p.width + id.x) * words);
    if (p.element_bytes >= 4) {
        for (uint w = 0; w < words; ++w)
            vk::RawBufferStore<uint>(to + 4 * w, vk::RawBufferLoad<uint>(at + 4 * w));
    } else {
        const uint64_t word = at & ~uint64_t(3);
        const uint shift = uint(at & 3) * 8u;
        const uint mask = p.element_bytes == 1 ? 0xffu : 0xffffu;
        vk::RawBufferStore<uint>(to, (vk::RawBufferLoad<uint>(word) >> shift) & mask);
    }
}
