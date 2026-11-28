#!/usr/bin/env python3
"""Fails when a file to be released holds byte runs of the games' programs.

    check_no_game_data.py <AppDir or file>...

Reference: the original SLUS/OVL files of each game, which the decomp builds
byte for byte (games/<ep>/build/<unit>/build/<unit>.bin), or XENO_REF_FILES
(a colon-separated list, e.g. files copied from your discs).

Every run of 32+ bytes shared with them is then looked up in the objects the
build compiled from the public decompilation's own source (games/<ep>/
build-pc/obj: src/, xmod/, the IOP sound driver):
  decomp   the same bytes are in those objects (tables the C source spells
           out, also present in the public repository); allowed
  text     mostly printable (strings); allowed
  lib      in a distro library copied as is (lib32/, lib64/: glibc, libm, ffmpeg's
           codecs): standard tables the PS2 program also linked in (newlib's libm, codec
           tables), not game data; listed, allowed
  retail   anything else (copied data, an unknown file); the check fails
Symbol names (from the binary's own symbol table) are listed for reference.
Writes the full list to build/game-data-check.txt.
"""
import bisect
import glob
import os
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
MIN_FAIL = 32


def run(cmd):
    return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout


def elf_layout(path):
    """[(file offset, size, vaddr)] of loadable sections, [(vaddr, size, name)] symbols."""
    secs = []
    try:
        out = run(['readelf', '-SW', path])
    except subprocess.CalledProcessError:
        return None, None
    for line in out.splitlines():
        p = line.replace('[ ', '[').split()
        if len(p) > 6 and p[0].startswith('[') and p[0] != '[Nr]':
            try:
                addr, off, size = int(p[3], 16), int(p[4], 16), int(p[5], 16)
            except ValueError:
                continue
            if addr and p[2] != 'NOBITS':
                secs.append((off, size, addr))
    syms = []
    for line in run(['nm', '-S', '--defined-only', path]).splitlines():
        p = line.split()
        if len(p) == 4:
            syms.append((int(p[0], 16), int(p[1], 16), p[3]))
    syms.sort()
    return secs, syms


def classify(va, n, syms, game_syms, port_syms):
    """Splits [va, va+n) by the symbols it covers: all bytes in game-source
    symbols (gaps of alignment padding between them allowed) = decomp."""
    addrs = [x[0] for x in syms]
    i = max(bisect.bisect_right(addrs, va) - 1, 0)
    names, cur, bad, gap_bytes = [], va, 0, 0
    end = va + n
    while cur < end:
        while i < len(syms) and syms[i][0] + max(syms[i][1], 1) <= cur:
            i += 1
        if i < len(syms) and syms[i][0] <= cur:
            a, sz, name = syms[i]
            stop = min(end, a + max(sz, 1))
            ok = name in game_syms and name not in port_syms
            if not ok:
                bad += stop - cur
            if not names or names[-1] != name:
                names.append(name if ok else name + '(!)')
            cur = stop
        else:
            nxt = syms[i][0] if i < len(syms) else end
            stop = min(end, nxt)
            if stop - cur > 15:
                bad += stop - cur
                names.append(f'<{stop - cur} bytes, no symbol>')
            gap_bytes += stop - cur
            cur = stop
    where = ', '.join(names[:4]) + (f' +{len(names) - 4} more' if len(names) > 4 else '')
    return ('retail' if bad else 'decomp'), where


def source_symbols():
    """Names defined by decomp source objects, and names defined by port code."""
    game, port = set(), set()
    for ep in ('ep1', 'ep2', 'ep3'):
        base = os.path.join(ROOT, 'games', ep, 'build-pc')
        for o in glob.glob(os.path.join(base, 'obj', '**', '*.o'), recursive=True) + \
                 glob.glob(os.path.join(base, 'iop_audio.o')):
            for line in run(['nm', '--defined-only', o]).splitlines():
                p = line.split()
                if len(p) == 3:
                    game.add(p[2])
        for o in glob.glob(os.path.join(base, 'pc', '*.o')) + glob.glob(os.path.join(base, 'ovl', '*.o')):
            if os.path.basename(o) in ('main.o', 'ov01.o', 'ov02.o', 'ov10.o', 'ov11.o', 'ov12.o'):
                continue        # link-glue copies of the game units: game objects
            for line in run(['nm', '--defined-only', o]).splitlines():
                p = line.split()
                if len(p) == 3:
                    port.add(p[2])
    return game, port


def main():
    targets = []
    for a in sys.argv[1:]:
        if os.path.isdir(a):
            for dp, _dn, fn in os.walk(a):
                for f in fn:
                    p = os.path.join(dp, f)
                    if os.path.isfile(p) and not os.path.islink(p):
                        targets.append(p)
        else:
            targets.append(a)
    refs = [r for r in os.environ.get('XENO_REF_FILES', '').split(':') if r]
    if not refs:
        refs = sorted(glob.glob(os.path.join(ROOT, 'games', '*', 'build', '*', 'build', '*.bin')))
    if not refs:
        sys.exit('check_no_game_data: no reference files (build the games or set XENO_REF_FILES)')
    finder = os.path.join(ROOT, 'build', 'find_runs')
    if not os.path.exists(finder) or os.path.getmtime(finder) < os.path.getmtime(os.path.join(ROOT, 'scripts', 'find_runs.c')):
        os.makedirs(os.path.dirname(finder), exist_ok=True)
        subprocess.run(['gcc', '-O2', '-o', finder, os.path.join(ROOT, 'scripts', 'find_runs.c')], check=True)
    out = subprocess.run([finder, '32'] + refs + ['--'] + targets, check=True, capture_output=True, text=True).stdout
    game_syms, port_syms = source_symbols()
    # bytes of the checked files that also occur in the decomp-source objects
    objs = []
    for ep in ('ep1', 'ep2', 'ep3'):
        base = os.path.join(ROOT, 'games', ep, 'build-pc')
        objs += glob.glob(os.path.join(base, 'obj', '**', '*.o'), recursive=True)
        objs += glob.glob(os.path.join(base, 'iop_audio.o'))
    covered = {}
    if objs:
        dec = subprocess.run([finder, '16'] + objs + ['--'] + targets, check=True, capture_output=True,
                             text=True).stdout
        for line in dec.splitlines():
            f, off, n, _rf, _roff, _kind = line.rsplit(' ', 5)
            covered.setdefault(f, []).append((int(off), int(off) + int(n)))
        for f in covered:
            covered[f].sort()

    blobs = {}

    def uncovered(f, a, b):
        """bytes of [a, b) in f outside decomp-object runs, not counting gaps of
        up to 24 bytes (a 16-byte search window cannot match across the
        boundary of two adjacent objects' data)"""
        left, cur, edges = 0, a, []
        for (s0, e0) in covered.get(f, []):
            if e0 <= cur:
                continue
            if s0 >= b:
                break
            if s0 > cur:
                edges.append((cur, s0))
            cur = max(cur, e0)
            if cur >= b:
                break
        if cur < b:
            edges.append((cur, b))
        data = blobs.setdefault(f, open(f, 'rb').read())
        # a gap fails when it is long and holds real content (not zero fill
        # around standard constants such as pi or a GIF tag)
        return sum(e - s0 for (s0, e) in edges if e - s0 > 24 and sum(1 for x in data[s0:e] if x) > 8)

    layouts = {}
    totals = {'decomp': 0, 'text': 0, 'retail': 0, 'lib': 0}
    lines = []
    for line in out.splitlines():
        f, off, n, rf, roff, kind = line.rsplit(' ', 5)
        off, n = int(off), int(n)
        if f not in layouts:
            layouts[f] = elf_layout(f)
        secs, syms = layouts[f]
        cls, where = 'retail', '?'
        if kind == 'text':
            cls = 'text'
        elif secs:
            va = next((a + off - o for (o, s, a) in secs if o <= off < o + s), None)
            if va is not None:
                _c, where = classify(va, n, syms, game_syms, port_syms)
        if cls != 'text':
            cls = 'decomp' if uncovered(f, off, off + n) == 0 else 'retail'
        lib = '/lib32/' in f or '/lib64/' in f
        if lib and cls == 'retail':
            cls = 'lib'         # distro library copied as is: a coincidence of standard constants
        totals[cls] += n
        lines.append(f'{cls:6} {n:7} {os.path.relpath(f, ROOT) if f.startswith(ROOT) else f}+{off:#x} {where}  '
                     f'<- {os.path.basename(os.path.dirname(os.path.dirname(os.path.dirname(rf))))}/'
                     f'{os.path.basename(rf)}+{int(roff):#x}')
    lines.sort(key=lambda l: (l.split()[0] != 'retail', -int(l.split()[1])))
    rep = os.path.join(ROOT, 'build', 'game-data-check.txt')
    with open(rep, 'w') as fh:
        fh.write('\n'.join(lines) + '\n')
    print(f'game data check: {len(targets)} files; shared runs: retail {totals["retail"]} bytes, '
          f'decomp-source tables {totals["decomp"]} bytes, strings {totals["text"]} bytes, '
          f'standard tables in distro libraries {totals["lib"]} bytes (list: {rep})')
    bad = [l for l in lines if l.startswith('retail')]
    if bad:
        print('FAIL: bytes of the original programs that no public source spells out:')
        print('\n'.join(bad[:30]))
        sys.exit(1)
    print('OK: no retail bytes beyond what the public decomp source spells out')


if __name__ == '__main__':
    main()
