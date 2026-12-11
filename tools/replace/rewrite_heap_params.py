# Rewrites user functions that take a heap resource as a parameter, which
# DXC's SPV_EXT_descriptor_heap mode rejects ("heap buffer alias cannot be
# passed to a user function"), to take its heap slot instead:
#
#   uint f(ByteAddressBuffer b, uint o) { ... b.Load(o) ... }
#   ByteAddressBuffer v = ResourceDescriptorHeap[E];   ... f(v, 4u) ...
# becomes
#   uint f(uint b__slot, uint o) { ByteAddressBuffer b = ResourceDescriptorHeap[NonUniformResourceIndex(b__slot)]; ... }
#   uint v__slot = E; ByteAddressBuffer v = ResourceDescriptorHeap[v__slot];   ... f(v__slot, 4u) ...
#
# Aliases may also come from a helper macro made by rewrite_heap_helpers.py
# (`T v = helper(args);`), whose `helper__slot(args)` gives the slot. An
# argument that is itself `helper(args)` or `ResourceDescriptorHeap[E]`
# becomes `helper__slot(args)` or `(E)`. Run
# after rewrite_heap_helpers.py. Written for larp-vk; carries no fork code.
import re, sys

TYPE = r'(?:RW)?[A-Za-z]*Buffer(?:<[^>]+>)?|(?:RW)?Texture[0-9A-Za-z]*(?:<[^>]+>)?'
IDENT = r'[A-Za-z_][A-Za-z0-9_]*'
func = re.compile(r'^(?P<ret>[A-Za-z_][\w<>, ]*?)\s+(?P<name>' + IDENT + r')\s*\((?P<params>[^)]*)\)\s*\{', re.M)
param = re.compile(r'^\s*(?P<ty>' + TYPE + r')\s+(?P<p>' + IDENT + r')\s*$')

functions, aliases = 0, 0


def calls(s, name):
    """(start of args, end of args, [args]) of each call of `name`, with
    nested brackets; arguments split at top-level commas."""
    for m in re.finditer(r'\b' + name + r'\s*\(', s):
        i, depth, args, start = m.end(), 1, [], m.end()
        while depth:
            ch = s[i]
            if ch in '([':
                depth += 1
            elif ch in ')]':
                depth -= 1
            elif ch == ',' and depth == 1:
                args.append(s[start:i])
                start = i + 1
            i += 1
        args.append(s[start:i - 1])
        yield m.end(), i - 1, args
for path in sys.argv[1:]:
    s = open(path).read()
    takes = {}  # function name -> indices of resource parameters
    def rewrite_function(m):
        global functions
        params = m.group('params').split(',')
        idx, inits = [], []
        for i, p in enumerate(params):
            pm = param.match(p)
            if not pm:
                continue
            idx.append(i)
            params[i] = f" uint {pm['p']}__slot" if i else f"uint {pm['p']}__slot"
            # NonUniformResourceIndex: a caller's index may vary across the wave.
            inits.append(f" {pm['ty']} {pm['p']} = ResourceDescriptorHeap[NonUniformResourceIndex({pm['p']}__slot)];")
        if not idx:
            return m.group(0)
        functions += 1
        takes[m.group('name')] = idx
        return f"{m.group('ret')} {m.group('name')}({','.join(params)}) {{" + ''.join(inits)
    s = func.sub(rewrite_function, s)
    helpers = set(re.findall(r'#define (' + IDENT + r')__slot\(', s))
    for inc in re.findall(r'#include\s+"([^"]+)"', s):
        try:
            helpers |= set(re.findall(r'#define (' + IDENT + r')__slot\(', open(__import__('os').path.join(__import__('os').path.dirname(path), inc)).read()))
        except OSError:
            pass
    if not takes:
        continue
    # Arguments passed in those positions.
    passed = set()
    for name, idx in takes.items():
        for _, _, args in calls(s, name):
            args = [a.strip() for a in args]
            for i in idx:
                if i < len(args) and re.fullmatch(IDENT, args[i]):
                    passed.add(args[i])
    # Give each passed alias a slot variable.
    for v in sorted(passed):
        decl = re.compile(r'^(?P<ind>\s*)(?P<ty>' + TYPE + r')\s+' + v +
                          r'\s*=\s*(?:ResourceDescriptorHeap\[(?P<e>.*)\]|(?P<h>' + IDENT + r')\((?P<a>.*)\))\s*;', re.M)
        def rewrite_alias(m):
            global aliases
            aliases += 1
            slot = m['e'] if m['e'] is not None else f"{m['h']}__slot({m['a']})"
            return f"{m['ind']}uint {v}__slot = {slot}; {m['ty']} {v} = ResourceDescriptorHeap[{v}__slot];"
        s, k = decl.subn(rewrite_alias, s)
        if not k:
            sys.exit(f'{path}: no declaration found for {v}')
    for name, idx in takes.items():
        for begin, end, args in reversed(list(calls(s, name))):
            for i in idx:
                if i >= len(args):
                    continue
                a = args[i].strip()
                if a in passed:
                    args[i] = args[i].replace(a, a + '__slot')
                elif (hm := re.fullmatch(r'(' + IDENT + r')\s*\((.*)\)', a, re.S)) and hm[1] in helpers:
                    args[i] = args[i].replace(a, f'{hm[1]}__slot({hm[2]})')
                elif (hm := re.fullmatch(r'ResourceDescriptorHeap\[(.*)\]', a, re.S)):
                    args[i] = args[i].replace(a, f'({hm[1]})')
            s = s[:begin] + ','.join(args) + s[end:]
    open(path, 'w').write(s)
print('functions rewritten:', functions, 'aliases given slots:', aliases)
