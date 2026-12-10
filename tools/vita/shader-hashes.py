# hashes.py FILE...: the SourceHash (VitaGxm.cpp) of every Cg program source in the given C++ files
import re, sys

BS = chr(92)
LIT = re.compile('"((?:[^"' + BS + BS + ']|' + BS + BS + '.)*)"|' + BS + 'b([A-Z_][A-Z0-9_]+)' + BS + 'b')

def unescape(t):
    out, i = '', 0
    while i < len(t):
        if t[i] == BS and i + 1 < len(t):
            c = t[i + 1]
            out += {'n': chr(10), 't': chr(9), BS: BS, '"': '"'}.get(c, c)
            i += 2
        else:
            out += t[i]
            i += 1
    return out

def lits(expr, macros):
    out = ''
    for m in LIT.finditer(expr):
        if m.group(1) is not None:
            out += unescape(m.group(1))
        elif m.group(2) in macros:
            out += macros[m.group(2)]
    return out

def fnv(src, frag):
    h = 0xcbf29ce484222325
    for b in [ord('F' if frag else 'V')] + list(src.encode()):
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    return '%016x' % h

for path in sys.argv[1:]:
    s = open(path, encoding='utf-8').read().replace(chr(13), '')
    macros = {}
    # macros: a #define whose lines end in a backslash
    lines = s.split(chr(10))
    i = 0
    while i < len(lines):
        if lines[i].startswith('#define ') and lines[i].rstrip().endswith(BS):
            name = lines[i].split()[1]
            body = ''
            i += 1
            while i < len(lines):
                body += lines[i] + chr(10)
                if not lines[i].rstrip().endswith(BS):
                    break
                i += 1
            macros[name] = lits(body, {})
        i += 1
    for m in re.finditer('const char ' + BS + '*const (k' + BS + 'w+)' + BS + 's*=' + BS + 's*(.*?);' + chr(10), s, re.S):
        src = lits(m.group(2), macros)
        if 'main(' not in src:
            continue
        frag = not src.lstrip().startswith('void')
        print(fnv(src, frag), m.group(1), 'F' if frag else 'V')
