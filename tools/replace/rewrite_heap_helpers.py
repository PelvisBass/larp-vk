# Rewrites one-line heap helper functions
#   T name(uint i) { T r = ResourceDescriptorHeap[EXPR]; return r; }
#   T name(uint i) { return ResourceDescriptorHeap[EXPR]; }
# into macros, so DXC's SPV_EXT_descriptor_heap mode sees direct heap access.
import re, sys
pat = re.compile(r'^(\s*)((?:RW)?[A-Za-z]*Buffer(?:<[^>]+>)?|(?:RW)?Texture[0-9A-Za-z]*(?:<[^>]+>)?|SamplerState|SamplerComparisonState|RaytracingAccelerationStructure)\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(\s*uint\s+([A-Za-z_][A-Za-z0-9_]*)\s*\)\s*\{\s*(?:\2\s+([A-Za-z_]+)\s*=\s*|return\s+)((?:Resource|Sampler)DescriptorHeap)\[(.*)\];\s*(?:return\s+\5\s*;\s*)?\}\s*$', re.M)
n = 0
for path in sys.argv[1:]:
    s = open(path).read()
    def rep(m):
        global n; n += 1
        ind, ty, name, arg, _, heap, expr = m.groups()
        expr = re.sub(r'\b%s\b' % arg, '(%s)' % arg, expr)
        # The companion `name__slot` gives the slot alone, for
        # rewrite_heap_params.py.
        return f'{ind}#define {name}({arg}) (({ty}){heap}[{expr}])\n{ind}#define {name}__slot({arg}) ({expr})'
    s2 = pat.sub(rep, s)
    if s2 != s: open(path, 'w').write(s2)
print("helpers rewritten:", n)
