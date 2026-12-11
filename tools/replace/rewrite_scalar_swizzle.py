# Rewrites a scalar's `.x` swizzle used as a GetDimensions out argument
# into the scalar itself. DXC's SPIR-V backend mishandles a swizzled
# scalar passed as an out argument: with a bound resource it emits invalid
# SPIR-V ("OpStore Pointer ... is not a logical pointer"), and with a
# descriptor-heap texture it crashes (DXC 1.10, 2026-12-09). SPIRV-Cross
# writes this form in its 1D `spvTextureSize` helper:
#
#   uint ret;
#   Tex.GetDimensions(Level, ret.x, Param);
#     -> Tex.GetDimensions(Level, ret, Param);
#
# Only names declared as scalars (`uint|int|float NAME;`) in the same
# function are rewritten; `.x` of a vector is left alone. Run after the
# other three rewrites (any order works).
#
# Written for larp-vk; carries no fork code.
import re, sys

SCALAR = re.compile(r'^\s*(?:uint|int|float)\s+([A-Za-z_]\w*)\s*;', re.M)
FUNC = re.compile(r'^[A-Za-z_][\w<>, ]*\s+[A-Za-z_]\w*\s*\([^;{]*\)\s*\{', re.M)

def functions(s):
    """(start, end) of each top-level function body, by brace matching."""
    for m in FUNC.finditer(s):
        depth, i = 0, m.end() - 1
        while i < len(s):
            if s[i] == '{': depth += 1
            elif s[i] == '}':
                depth -= 1
                if depth == 0:
                    yield m.start(), i + 1
                    break
            i += 1

def rewrite(s):
    count = 0
    out, last = [], 0
    for a, b in functions(s):
        body = s[a:b]
        for name in set(SCALAR.findall(body)):
            def fix(call):
                nonlocal count
                text, n = re.subn(r'\b' + re.escape(name) + r'\.x\b', name, call.group(0))
                count += n
                return text
            body = re.sub(r'GetDimensions\([^;]*\)', fix, body)
        out.append(s[last:a]); out.append(body); last = b
    out.append(s[last:])
    return ''.join(out), count

if __name__ == '__main__':
    total = 0
    for path in sys.argv[1:]:
        s, n = rewrite(open(path).read())
        if n:
            open(path, 'w').write(s)
            print(f'{path}: {n}')
        total += n
    print(f'{total} swizzled scalar out arguments rewritten')
