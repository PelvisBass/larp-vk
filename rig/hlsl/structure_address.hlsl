// Ray queries through acceleration structures given by device address
// (the host builds them, as the fork does; a Vulkan acceleration structure
// has a device address, and that is all a ray query needs), in the
// replacement-shader contract: user data in b0
// space0, root views by push address. DXC's heap mode rejects a heap
// acceleration structure; this takes the address from a per-slot table
// and converts it at the trace (OpConvertUToAccelerationStructureKHR).
// Written for larp-vk.
cbuffer UserData : register(b0, space0) { uint4 ud; };
ByteAddressBuffer structure_addresses : register(t247, space1);
RWByteAddressBuffer o : register(u0, space1);
// A root scene as rewrite_structures.py leaves it: its address, read from
// the push data that holds it (contract: b248 space1).
cbuffer scene0__push : register(b248, space1) { uint64_t scene0; };

[[vk::ext_extension("SPV_KHR_ray_query")]]
[[vk::ext_capability(/* RayQueryKHR */ 4472)]]
[[vk::ext_instruction(/* OpConvertUToAccelerationStructureKHR */ 4447)]]
RaytracingAccelerationStructure structure_at(uint64_t address);

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint slot = ud.x;
    RayDesc r;
    r.Origin = float3(float(id.x) + 0.5, 0.25, -1.0);
    r.Direction = float3(0, 0, 1);
    r.TMin = 0;
    r.TMax = 100;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    // Passed straight in: an acceleration structure held in a variable or
    // passed to a function makes DXC emit invalid SPIR-V.
    q.TraceRayInline(structure_at(structure_addresses.Load<uint64_t>(slot * 8)), RAY_FLAG_NONE, 0xff, r);
    while (q.Proceed()) {}
    o.Store(id.x * 4, q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1u + q.CommittedInstanceID() : 0u);
    RayQuery<RAY_FLAG_FORCE_OPAQUE> root;
    root.TraceRayInline(structure_at(scene0), RAY_FLAG_NONE, 0xff, r);
    while (root.Proceed()) {}
    o.Store(256 + id.x * 4, root.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1u + root.CommittedInstanceID() : 0u);
}
