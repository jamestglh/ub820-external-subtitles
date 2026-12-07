#!/usr/bin/env python3
"""The ufs v3 tool's exit funnel, enforced on its source.

Every exit of the tool after argv and descriptors were accepted goes through leave(), and every op
ends through op_end() (the post-check, then P_END). This scan fails on any other way out:

  E1  ufs3_exit is called only by leave();
  E2  no exit, _exit, _Exit, abort, exit_group, raise, kill or __builtin_trap in the tool's sources;
  E3  ufs3_main returns only `return UB_UFS_USAGE;`, and only before the run's grammar is set up
      (ub_ufs_gram_init: no provider call and no record can precede it); its body ends with
      `leave(LEAVE_RUN);`;
  E4  the op functions (op_read, op_write, op_mkdir, unstage) return only op_end(...) or
      unstage(...), and each body ends with such a return;
  E5  P_END is recorded only in op_end;
  E6  leave() is called only with LEAVE_RUN (in ufs3_main alone), LEAVE_LOST (in record() alone: a
      record that cannot go out) or LEAVE_NO_LAYER (in provider() alone: UFS_Init failed);
  E7  leave() and ufs3_exit are declared noreturn;
  E8  the post-check invariant itself: op_end opens with
      `if (R.unchecked && !R.check_failed && !check(R.last_call))`, and R.unchecked is cleared only in
      check() and op_end();
  E9  every provider call owes that check: owe() sets R.unchecked; every pv_* wrapper calls owe()
      first; a UFS_ call appears only in its pv_* wrapper, UFS_Init only in provider(),
      UFS_GetMediaInfo only in check(), and the tie's mount_read (UFS_Open/Read/Close) only under
      check() (mount_read called by anchor_tie alone, anchor_tie by check alone).
The scan guards the source's shape; the behaviour (a provider failure with a swap, at every edge)
is tested in store_ufs3_test and store_grammar_test.

Usage: ufs3_exit_scan.py <source root>            scan tools/ufs/ufs3*.c
       ufs3_exit_scan.py --self-test <source root> also prove the scan catches each negative control
"""
import re
import sys

TOOL = ['tools/ufs/ufs3.c', 'tools/ufs/ufs3_disk.c', 'tools/ufs/ufs3_os.c']
OPS = ['op_read', 'op_write', 'op_mkdir', 'unstage']


def strip(src):
    """Comments and string/char literals blanked (newlines kept), so tokens inside them never count."""
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if src.startswith('/*', i):
            j = src.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r'[^\n]', ' ', src[i:j])); i = j
        elif src.startswith('//', i):
            j = src.find('\n', i)
            j = n if j < 0 else j
            out.append(' ' * (j - i)); i = j
        elif c in '"\'':
            j = i + 1
            while j < n and src[j] != c:
                j += 2 if src[j] == '\\' else 1
            out.append(c + re.sub(r'[^\n]', ' ', src[i + 1:j]) + c); i = j + 1
        else:
            out.append(c); i += 1
    return ''.join(out)


def functions(code):
    """name -> (body start, body end) for every function definition at file scope."""
    found, depth, i = {}, 0, 0
    head = re.compile(r'\b([A-Za-z_]\w*)\s*\([^;{}()]*(?:\([^()]*\)[^;{}()]*)*\)\s*(?:__attribute__\s*\(\([^)]*\)\))?\s*\{')
    while i < len(code):
        if depth == 0:
            m = head.match(code, i)
            if m and m.group(1) not in ('if', 'for', 'while', 'switch', 'return', 'sizeof'):
                start = m.end() - 1
                d, j = 0, start
                while j < len(code):
                    if code[j] == '{': d += 1
                    elif code[j] == '}':
                        d -= 1
                        if d == 0: break
                    j += 1
                found[m.group(1)] = (start + 1, j)
                i = j + 1
                continue
        if code[i] == '{': depth += 1
        elif code[i] == '}': depth -= 1
        i += 1
    return found


def owner(funcs, pos):
    for name, (a, b) in funcs.items():
        if a <= pos < b:
            return name
    return None


def callers(code, funcs, name):
    """The functions whose bodies call name()."""
    return {owner(funcs, m.start()) for m in re.finditer(r'\b' + name + r'\s*\(', code)} - {None}


def scan(files):
    """files: {path: text}. Returns the list of violations."""
    bad = []
    for path, text in files.items():
        code = strip(text)
        funcs = functions(code)
        line = lambda p: code.count('\n', 0, p) + 1
        for m in re.finditer(r'\b(exit|_exit|_Exit|abort|exit_group|raise|kill|__builtin_trap)\s*\(', code):
            bad.append(f'E2 {path}:{line(m.start())}: {m.group(1)}() is a way out around leave()')
        for m in re.finditer(r'\bufs3_exit\s*\(', code):
            decl = re.match(r'\bufs3_exit\s*\(\s*int\b', code[m.start():])
            if not decl and owner(funcs, m.start()) != 'leave':
                bad.append(f'E1 {path}:{line(m.start())}: ufs3_exit called outside leave()')
        for m in re.finditer(r'\brecord\s*\(\s*UB_UFS_P_END\b', code):
            if owner(funcs, m.start()) != 'op_end':
                bad.append(f'E5 {path}:{line(m.start())}: P_END recorded outside op_end')
        for m in re.finditer(r'\bleave\s*\(\s*(\w*)\s*\)', code):
            who, arg = owner(funcs, m.start()), m.group(1)
            if who is None:
                continue                                                  # the prototype
            if arg not in ('LEAVE_RUN', 'LEAVE_LOST', 'LEAVE_NO_LAYER'):
                bad.append(f'E6 {path}:{line(m.start())}: leave({arg})')
            elif arg == 'LEAVE_RUN' and who != 'ufs3_main':
                bad.append(f'E6 {path}:{line(m.start())}: leave(LEAVE_RUN) outside ufs3_main')
            elif arg == 'LEAVE_LOST' and who != 'record':
                bad.append(f'E6 {path}:{line(m.start())}: leave(LEAVE_LOST) outside record()')
            elif arg == 'LEAVE_NO_LAYER' and who != 'provider':
                bad.append(f'E6 {path}:{line(m.start())}: leave(LEAVE_NO_LAYER) outside provider()')
        for m in re.finditer(r'\bR\.unchecked\s*=\s*0\b', code):
            if owner(funcs, m.start()) not in ('check', 'op_end'):
                bad.append(f'E8 {path}:{line(m.start())}: R.unchecked cleared outside check() and op_end()')
        allowed = {'UFS_Init': ('provider',), 'UFS_GetMediaInfo': ('check',)}
        for m in re.finditer(r'\b(UFS_[A-Za-z]+)\s*\(', code):
            who, fn = owner(funcs, m.start()), m.group(1)
            if who is None:
                continue                                                  # the declarations
            ok = allowed.get(fn, ())
            if who in ok or (who.startswith('pv_') and fn not in allowed) or (who == 'mount_read' and fn in ('UFS_Open', 'UFS_Read', 'UFS_Close')):
                continue
            bad.append(f'E9 {path}:{line(m.start())}: {fn} called in {who}() around the owed check')
        if not path.endswith('ufs3.c'):
            continue
        for need in ['ufs3_main', 'leave', 'op_end'] + OPS:
            if need not in funcs:
                bad.append(f'E0 {path}: function {need} not found')
        if not re.search(r'\bvoid\s+ufs3_exit\s*\(\s*int(?:\s+\w+)?\s*\)\s*__attribute__\s*\(\(\s*noreturn', code):
            bad.append(f'E7 {path}: ufs3_exit not declared noreturn')
        if not re.search(r'\bstatic\s+void\s+leave\s*\(\s*int\s+\w+\s*\)\s*__attribute__\s*\(\(\s*noreturn', code):
            bad.append(f'E7 {path}: leave not declared noreturn')
        if 'op_end' in funcs:
            a, b = funcs['op_end']
            first = re.search(r'\bif\s*\(', code[a:b])
            guard = re.sub(r'\s+', '', code[a + first.start():a + first.start() + 120]) if first else ''
            if not guard.startswith('if(R.unchecked&&!R.check_failed&&!check(R.last_call))'):
                bad.append(f'E8 {path}: op_end does not open with the owed post-check')
        if 'owe' in funcs and re.sub(r'\s+', '', code[funcs['owe'][0]:funcs['owe'][1]]) != 'R.unchecked=1;R.last_call=call;':
            bad.append(f'E9 {path}: owe() does not mark the check owed')
        for name, (a, b) in funcs.items():
            if name.startswith('pv_') and not re.match(r'\s*owe\s*\(', code[a:b]):
                bad.append(f'E9 {path}: {name} does not owe the check first')
        if callers(code, funcs, 'mount_read') - {'anchor_tie'} or callers(code, funcs, 'anchor_tie') - {'check'}:
            bad.append(f'E9 {path}: the tie\'s own provider reads run outside check()')
        if 'ufs3_main' in funcs:
            a, b = funcs['ufs3_main']
            body = code[a:b]
            init = re.search(r'\bub_ufs_gram_init\s*\(', body)
            for m in re.finditer(r'\breturn\b([^;]*);', body):
                if m.group(1).strip() != 'UB_UFS_USAGE':
                    bad.append(f'E3 {path}:{line(a + m.start())}: ufs3_main returns {m.group(1).strip() or "nothing"}')
                elif not init or m.start() > init.start():
                    bad.append(f'E3 {path}:{line(a + m.start())}: ufs3_main returns after the run began')
            stmts = [s.strip() for s in body.split(';') if s.strip()]
            if not stmts or stmts[-1].split('}')[-1].strip() != 'leave(LEAVE_RUN)':
                bad.append(f'E3 {path}: ufs3_main does not end with leave(LEAVE_RUN)')
        for op in OPS:
            if op not in funcs:
                continue
            a, b = funcs[op]
            body = code[a:b]
            for m in re.finditer(r'\breturn\b([^;]*);', body):
                if not re.match(r'\s*(op_end|unstage)\s*\(', m.group(1)):
                    bad.append(f'E4 {path}:{line(a + m.start())}: {op} returns {m.group(1).strip() or "nothing"} without op_end')
            last = [s.strip() for s in body.split(';') if s.strip()]
            if not last or not re.match(r'return\s+(op_end|unstage)\s*\(', last[-1].split('}')[-1].strip()):
                bad.append(f'E4 {path}: {op} does not end with a return through op_end')
    return bad


# Negative controls: each re-inserts one way around the funnel; the scan must name it.
CONTROLS = [
    ('a return from ufs3_main after the run began', 'E3',
     ' ub_ufs_gram_init(&R.g, &gc, R.token);\n', ' ub_ufs_gram_init(&R.g, &gc, R.token);\n if (count > 3) return UB_UFS_USAGE;\n'),
    ('a status return from ufs3_main', 'E3',
     ' leave(LEAVE_RUN);\n}', ' return 0;\n}'),
    ('_exit in op_write', 'E2',
     ' if (!check(UB_UFS_C_OPEN_BACK)) return op_end(lost(), 0);', ' if (!check(UB_UFS_C_OPEN_BACK)) _exit(13);'),
    ('ufs3_exit in record', 'E1',
     '  leave(LEAVE_LOST);\n }\n}', '  ufs3_exit(14);\n }\n}'),
    ('a plain return in op_write', 'E4',
     ' return op_end(UB_UFS_DONE, 0);                                          /* its post-check',
     ' return UB_UFS_DONE;                                          /* its post-check'),
    ('P_END recorded in op_read', 'E5',
     ' if (rc || closed) return op_end(', ' if (rc || closed) record(UB_UFS_P_END, UB_UFS_C_NONE, 14, 0);\n if (rc || closed) return op_end('),
    ('abort in check', 'E2',
     'fail:\n R.check_failed = 1;', 'fail:\n abort();\n R.check_failed = 1;'),
    ('leave(LEAVE_RUN) in an op', 'E6',
     ' if (!check(UB_UFS_C_MKDIR)) return op_end(lost(), 0);', ' if (!check(UB_UFS_C_MKDIR)) leave(LEAVE_RUN);'),
    ('W1 ends by leave(LEAVE_LOST) after its delivered failure record', 'E6',
     '  call_fail(UB_UFS_C_OPEN_NEW, rc, temp);\n  return op_end(UB_UFS_FAILED, 0);', '  call_fail(UB_UFS_C_OPEN_NEW, rc, temp);\n  leave(LEAVE_LOST);'),
    ('the post-check guard disabled in op_end', 'E8',
     ' if (R.unchecked && !R.check_failed && !check(R.last_call)) {', ' if (0 && R.unchecked && !R.check_failed && !check(R.last_call)) {'),
    ('the owed check cleared in an op', 'E8',
     ' if (rc || closed) return op_end(', ' R.unchecked = 0;\n if (rc || closed) return op_end('),
    ('a provider call around its wrapper', 'E9',
     ' if ((rc = pv_unlink(UB_UFS_C_UNLINK_NEW, temp)) != 0)', ' if ((rc = UFS_Unlink(temp)) != 0)'),
    ('a Stat around its wrapper', 'E9',
     ' rc = pv_stat(path, stat_buf);', ' rc = UFS_Stat(path, stat_buf);'),
    ('a wrapper that owes nothing', 'E9',
     '{ owe(UB_UFS_C_MKDIR); return UFS_MkDir(p, 0700u); }', '{ return UFS_MkDir(p, 0700u); }'),
    ('owe() that marks nothing', 'E9',
     'static void owe(uint8_t call) { R.unchecked = 1; R.last_call = call; }', 'static void owe(uint8_t call) { R.last_call = call; }'),
]


def main(argv):
    self_test = '--self-test' in argv
    root = [a for a in argv[1:] if a != '--self-test']
    root = root[0] if root else '.'
    files = {p: open(f'{root}/{p}', encoding='utf-8').read() for p in TOOL}
    bad = scan(files)
    for b in bad:
        print('FAIL ufs3_exit_scan', b)
    fails = len(bad)
    caught = 0
    if self_test:
        for what, rule, old, new in CONTROLS:
            text = files['tools/ufs/ufs3.c']
            if text.count(old) != 1:
                print(f'FAIL ufs3_exit_scan: negative control "{what}": anchor not found once'); fails += 1; continue
            found = scan(dict(files, **{'tools/ufs/ufs3.c': text.replace(old, new)}))
            if not any(f.startswith(rule) for f in found):
                print(f'FAIL ufs3_exit_scan: negative control "{what}" not caught (wanted {rule}; got {found})'); fails += 1
            else:
                caught += 1
    print(f'ufs3_exit_scan {"FAILED" if fails else "passed"} ({fails} failures): E1-E9 on {len(TOOL)} files'
          + (f'; {caught}/{len(CONTROLS)} negative controls caught' if self_test else ''))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
