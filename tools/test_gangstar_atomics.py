"""Direct atomic helpers: the replaced libgcc helpers are the ones in the ELF."""
from pathlib import Path
import re, struct
p = next((x for x in (Path('../work/libgl2jni.so'), Path('work/libgl2jni.so')) if x.exists()), None)
if not p:
    print('Atomic helpers: skipped (libgl2jni.so not available)')
    raise SystemExit
so = p.read_bytes()
src = Path('source/gangstar_atomics.c').read_text()
def array(name):
    body = re.search(r'static const uint32_t %s\[\] = \{(.*?)\};' % name, src, re.S).group(1)
    return [int(x, 16) for x in re.findall(r'0x[0-9a-f]+', body)]
offsets = {name: int(off, 16) for name, off in re.findall(r'(\w+) = so_mod\.text_base \+ (0x[0-9a-f]+)', src)}
calls = {}
for name, helper in (('add', 'engine_add'), ('sub', 'engine_sub'), ('cas', 'engine_cas')):
    start, words = offsets[name], array(helper)
    assert [struct.unpack_from('<I', so, start + 4 * i)[0] for i in range(len(words))] == words, name
    # Each one ends at the kernel cmpxchg literal and loads it into a register.
    assert struct.unpack_from('<I', so, start + 4 * len(words))[0] == 0xffff0fc0, name
    calls[name] = sum(1 for o in range(0x3714e0, 0x3714e0 + 0x91e240, 4)
                      if (lambda w: (w & 0x0f000000) == 0x0b000000 and
                          (o + 8 + ((w & 0xffffff) << 8 >> 6 if not (w & 0x800000) else ((w & 0xffffff) - 0x1000000) * 4)) == start)
                      (struct.unpack_from('<I', so, o)[0]))
assert calls['add'] + calls['sub'] > 3000, calls
# Refcount ordering: both keep the leading barrier; add has no trailing one; sub
# issues it only when the count reaches zero. The default variant keeps both.
refcount = src[src.index('#ifdef GANGSTAR_REFCOUNT_ATOMICS'):src.index('#else', src.index('#ifdef GANGSTAR_REFCOUNT_ATOMICS'))]
fn = lambda block, name: re.search(r'int %s\(.*?\n}\n' % name, block, re.S).group(0)
add, sub = fn(refcount, 'gangstar_sync_add_and_fetch_4'), fn(refcount, 'gangstar_sync_sub_and_fetch_4')
assert add.count('dmb') == 1 and add.index('dmb') < add.index('ldrex'), add
assert sub.index('dmb    ish') < sub.index('ldrex') and sub.count('dmb') == 2 and 'cmp    r2, #0\\n"\n        "bxne   lr\\n"\n        "dmb    ish' in sub, sub
default = src[src.index('#else', src.index('#ifdef GANGSTAR_REFCOUNT_ATOMICS')):]
assert fn(default, 'gangstar_sync_add_and_fetch_4').count('dmb    ish') == 2 and fn(default, 'gangstar_sync_sub_and_fetch_4').count('dmb    ish') == 2
assert '    gangstar_atomics_install();' in Path('source/patch.c').read_text()
print('Atomic helpers: exact engine bytes, kernel cmpxchg literals and %d/%d/%d call sites verified' % (calls['add'], calls['sub'], calls['cas']))
