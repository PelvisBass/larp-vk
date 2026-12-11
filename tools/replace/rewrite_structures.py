# Rewrites ray-tracing acceleration structures into device addresses (S5),
# because DXC's SPV_EXT_descriptor_heap mode rejects a heap acceleration
# structure, and DXC emits invalid SPIR-V when one is held in a variable or
# passed to a function. Run after rewrite_heap_helpers.py and
# rewrite_heap_params.py.
#
#   RaytracingAccelerationStructure s0 : register(tN, space1);
#     -> cbuffer s0__push : register(bN, space1) { uint64_t s0; };
#        (the contract maps bN in space1 to the push data that holds the
#        root structure's address: the same bytes tN's push address uses)
#   RaytracingAccelerationStructure v = ResourceDescriptorHeap[E];
#     -> uint64_t v = structure_address(E);
#        (t247 space1: a raw buffer of 64-bit structure addresses per view
#        heap slot, 0 where the slot shows no structure)
#   f(RaytracingAccelerationStructure p, ...) -> f(uint64_t p, ...)
#   TraceRayInline(p, ...) -> TraceRayInline(structure_at(p), ...)
#        (OpConvertUToAccelerationStructureKHR, at the trace)
#
# Written for larp-vk; carries no fork code.
import re, sys

IDENT = r'[A-Za-z_][A-Za-z0-9_]*'
AS = 'RaytracingAccelerationStructure'
PRELUDE = '''#ifndef LARPVK_STRUCTURE_AT
#define LARPVK_STRUCTURE_AT
// larp-vk: acceleration structures by address (tools/replace/rewrite_structures.py).
[[vk::ext_extension("SPV_KHR_ray_query")]]
[[vk::ext_capability(/* RayQueryKHR */ 4472)]]
[[vk::ext_instruction(/* OpConvertUToAccelerationStructureKHR */ 4447)]]
RaytracingAccelerationStructure structure_at(uint64_t address);
ByteAddressBuffer structure_addresses : register(t247, space1);
#define structure_address(slot) (structure_addresses.Load<uint64_t>((slot) * 8u))
#endif
'''

counts = dict(roots=0, heap=0, params=0, traces=0)
for path in sys.argv[1:]:
    s = open(path).read()
    if AS not in s:
        continue
    def root(m):
        counts['roots'] += 1
        return f"cbuffer {m[1]}__push : register(b{m[2]}, space{m[3]}) {{ uint64_t {m[1]}; }};"
    s = re.sub(r'(?:\buniform\s+)?' + AS + r'\s+(' + IDENT + r')\s*:\s*register\(\s*t(\d+)\s*,\s*space(\d+)\s*\)\s*;', root, s)
    def heap(m):
        counts['heap'] += 1
        return f"uint64_t {m[1]} = structure_address({m[2]});"
    s = re.sub(AS + r'\s+(' + IDENT + r')\s*=\s*ResourceDescriptorHeap\[(.*?)\]\s*;', heap, s)
    def param(m):
        counts['params'] += 1
        return f"uint64_t {m[1]}"
    s = re.sub(r'(?<![\w])' + AS + r'\s+(' + IDENT + r')(?=\s*[,)])', param, s)
    def trace(m):
        counts['traces'] += 1
        return f"{m[1]}TraceRayInline(structure_at({m[2]}),"
    s = re.sub(r'(\.\s*)TraceRayInline\(\s*(' + IDENT + r')\s*,', trace, s)
    if AS in s.replace('RaytracingAccelerationStructure structure_at', ''):
        sys.exit(f'{path}: an acceleration structure use left unrewritten')
    # The prelude goes after the last #include (or at the top).
    incs = list(re.finditer(r'^#include[^\n]*\n', s, re.M))
    at = incs[-1].end() if incs else 0
    s = s[:at] + PRELUDE + s[at:]
    open(path, 'w').write(s)
print('roots %(roots)d, heap structures %(heap)d, parameters %(params)d, traces %(traces)d' % counts)
