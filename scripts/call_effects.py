#!/usr/bin/env python3
"""Interprocedural register and flag effects of the lifted functions (for lift32's narrowed calls).

For every catalogued function:
  reads   registers whose value on entry it may use (any instruction that reads one, its callees' reads)
  mods    registers whose value on return may differ from entry (any write, its callees' mods, less what it
          saves on entry and restores before every return)
  wb      registers whose global may change while it runs (its mods, its callees' wb, what it stores for a
          narrowed call: its callees' reads; all eight after a direct tail jump): what it writes back on return
  flags   whether it may read the flags it is called with (its entry block reads them before an
          instruction that sets all six)
A function that calls or jumps through a pointer, an import, an override, an excluded or unlifted address,
or that has a host hook or an instruction the lifter does not model, reads and modifies everything. The sets
are closed over the call graph (direct calls and direct tail jumps), so they hold for whatever the callee runs.

With RECOMP_LOCAL_REGS a call then writes only the callee's `reads` to the globals before it and reloads only
its `mods` after it, and a function's return writes back only its `wb`: every other register's global is
the same as when it was entered, so a caller that reloads all eight (an indirect call) finds the right values.

  call_effects.py <analysis.exe> <catalog.json> [out.json]     (stats; writes the table when out is given)
"""
import json, os, sys, collections

HERE = os.path.dirname(os.path.abspath(__file__))
PCRECOMP = os.environ.get("PCRECOMP", os.path.normpath(os.path.join(HERE, "..", "..", "pcrecomp")))
for sub in ("pe", "disasm", "lift"):
    sys.path.insert(0, os.path.join(PCRECOMP, "tools", sub))
from capstone import Cs, CS_ARCH_X86, CS_MODE_32          # noqa: E402
from capstone import x86_const as X                        # noqa: E402

REGS = ["eax", "ecx", "edx", "ebx", "esp", "esi", "edi", "ebp"]   # bit i = REGS[i] (recomp_types.h order)
ALL = 0xFF
ESP = 1 << 4
CANON = {}
for full, parts in {"eax": "eax ax al ah", "ecx": "ecx cx cl ch", "edx": "edx dx dl dh", "ebx": "ebx bx bl bh",
                    "esp": "esp sp spl", "esi": "esi si sil", "edi": "edi di dil", "ebp": "ebp bp bpl"}.items():
    for p in parts.split():
        CANON[p] = 1 << REGS.index(full)
FULL32 = {"eax", "ecx", "edx", "ebx", "esp", "esi", "edi", "ebp"}

STATUS = ["OF", "SF", "ZF", "PF", "CF", "AF"]
TEST = 0
WRITE = {f: 0 for f in STATUS}
for f in STATUS:
    TEST |= getattr(X, f"X86_EFLAGS_TEST_{f}")
    for kind in ("MODIFY", "RESET", "SET", "UNDEFINED"):
        WRITE[f] |= getattr(X, f"X86_EFLAGS_{kind}_{f}", 0)
KILL_WHITELIST = {"add", "sub", "and", "or", "xor", "cmp", "test", "neg"}   # the lifter replaces its whole flag state
# The hand-written overrides (src/runtime/overrides.c): what each reads and changes. A new override needs an entry
# here or it reads and modifies everything (always safe).
EAX, EDX = 1, 4
OVERRIDE_EFFECTS = {
    0x006F5FC5: (ESP, EAX | ESP),          # Cyrix probe: eax = 0
    0x0075CFD0: (ESP, EAX | ESP),          # memmove: arguments on the stack, eax = dst
    0x0075DD28: (ESP, EAX | EDX | ESP),    # _ftol: st0 -> edx:eax
    0x0075BED4: (ESP, EAX | EDX | ESP),    # _ftol2
}
UNMODELLED = {"int", "int3", "into", "ud2", "hlt", "iretd", "iret", "retf", "sysenter", "syscall", "cpuid", "rdtsc"}


SAVEABLE = {"ebx", "esi", "edi", "ebp"}


def decode(md, img, base, fd, hooks, lifted, special):
    """A function as blocks of items, split at calls: ("seg", use, def) for a run of instructions (registers read
    before written in it, registers written), ("call", target), ("ret",), ("tail", target). Also the registers its
    entry block saves (push, in order) and whether it reads or writes everything (None: an unknown transfer)."""
    starts = {s for s, e, succ, ex in fd["blocks"]}
    blocks, everything, pushes = {}, False, []
    for s, e, succ, ex in fd["blocks"]:
        items, use, dfn = [], 0, 0
        insns = list(md.disasm(img[s - base:e - base], s))
        for ins in insns:
            m = ins.mnemonic
            if ins.address in hooks or m in UNMODELLED:
                everything = True
            rd, wr = ins.regs_access()
            u = d = 0
            for reg in rd:
                u |= CANON.get(ins.reg_name(reg), 0)
            for reg in wr:
                n = ins.reg_name(reg)
                bit = CANON.get(n, 0)
                d |= bit
                if bit and n not in FULL32:
                    u |= bit          # a partial write merges into the old value
            if s == fd["address"] and m == "push" and ins.op_str in SAVEABLE and not ((use | dfn) & CANON[ins.op_str]) \
                    and ins.op_str not in [p for p, _ in pushes]:
                pushes.append((ins.op_str, ins.address))
            tgt = None
            if m == "call" or m.startswith("j") or m.startswith("loop"):
                op = ins.operands[0] if ins.operands else None
                tgt = (op.imm & 0xFFFFFFFF) if op is not None and op.type == X.X86_OP_IMM else None
            known = lambda a: a in lifted and (a not in special or a in OVERRIDE_EFFECTS)
            if m == "call":
                use |= u & ~dfn & ~ESP; dfn |= d & ~ESP      # (the push of the return address: esp, kept apart)
                items.append(("seg", use | ESP, dfn)); use = dfn = 0
                if tgt is None or not known(tgt):
                    everything = True
                else:
                    items.append(("call", tgt))
                continue
            use |= u & ~dfn; dfn |= d
            if m in ("ret", "retn"):
                items.append(("seg", use, dfn)); use = dfn = 0
                items.append(("ret",))
            elif m == "jmp":
                if tgt is None:
                    everything = True
                elif tgt not in starts:
                    items.append(("seg", use, dfn)); use = dfn = 0
                    if known(tgt):
                        items.append(("tail", tgt))
                    else:
                        everything = True
            elif (m.startswith("j") or m.startswith("loop")) and (tgt is None or tgt not in starts):
                everything = True
        if use or dfn:
            items.append(("seg", use, dfn))
        blocks[s] = (items, [x for x in succ if x in starts], insns)
    return blocks, everything, pushes


def restored_set(blocks, pushes):
    """The saved registers every return pops back, in reverse order, just before its `ret`; none if any exit
    is a tail jump or a return does not restore them all."""
    if not pushes:
        return 0, set()
    want = [p for p, _ in reversed(pushes)]
    any_ret = False
    for items, succ, insns in blocks.values():
        if any(it[0] == "tail" for it in items):
            return 0, set()
        if not insns or insns[-1].mnemonic not in ("ret", "retn"):
            continue
        any_ret = True
        popped = []
        for ins in reversed(insns[:-1]):
            if ins.mnemonic == "pop" and ins.op_str in SAVEABLE:
                popped.insert(0, ins.op_str)
            elif ins.mnemonic == "leave":
                popped.insert(0, "ebp")
            elif ins.mnemonic == "mov" and ins.op_str == "esp, ebp":
                continue
            else:
                break
        if popped[-len(want):] != want:
            return 0, set()
    if not any_ret:
        return 0, set()
    mask = 0
    for p, _ in pushes:
        mask |= CANON[p]
    return mask, {a for _, a in pushes}


def liveness(blocks, entry, reads, mods_f, eff_of):
    """Registers live on entry. A call uses its callee's reads; a return uses what the function hands back
    (mods_f); a tail jump uses the target's reads and mods_f."""
    live_in = {b: 0 for b in blocks}
    changed = True
    while changed:
        changed = False
        for b in sorted(blocks, reverse=True):
            items, succ, _ = blocks[b]
            live = 0
            for x in succ:
                live |= live_in[x]
            for it in reversed(items):
                k = it[0]
                if k == "seg":
                    live = (live & ~it[2]) | it[1]
                elif k == "call":
                    live |= eff_of(it[1])[0] | ESP
                elif k == "ret":
                    live = mods_f | ESP
                elif k == "tail":
                    live = eff_of(it[1])[0] | mods_f | ESP
            if live != live_in[b]:
                live_in[b] = live
                changed = True
    return live_in.get(entry, ALL)


def analyse(exe, catalog):
    import pefile
    pe = pefile.PE(exe, fast_load=True)
    base = pe.OPTIONAL_HEADER.ImageBase
    img = pe.get_memory_mapped_image()
    cfg = os.path.join(HERE, "..", "config")
    sys.path.insert(0, HERE)
    from run_lift import read_va_list
    overrides = set(read_va_list(os.path.join(cfg, "overrides.txt")))
    special = overrides | set(read_va_list(os.path.join(cfg, "exclude.txt")))
    build = os.environ.get("NFSU2_EXE_BUILD", "")
    hooks = set(read_va_list(os.path.join(cfg, f"hooks-{build}.txt" if build else "hooks.txt")))
    fds = json.load(open(catalog))["functions"]
    lifted = {fd["address"] for fd in fds}
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    md.detail = True

    fixed, info, flags, edges = {}, {}, {}, collections.defaultdict(set)
    for fd in fds:
        a = fd["address"]
        if a in overrides and a in OVERRIDE_EFFECTS:
            fixed[a] = OVERRIDE_EFFECTS[a]; flags[a] = False
            continue
        if a in special:
            fixed[a] = (ALL, ALL); flags[a] = True
            continue
        blocks, everything, pushes = decode(md, img, base, fd, hooks, lifted, special)
        if everything:
            fixed[a] = (ALL, ALL); flags[a] = True
            continue
        restored, saves = restored_set(blocks, pushes)
        if saves:   # the saving pushes do not read the register for the function's own purposes
            blocks = strip_saves(md, img, base, fd, blocks, saves, hooks, lifted, special)
        w = 0
        for items, succ, insns in blocks.values():
            for it in items:
                if it[0] == "seg":
                    w |= it[2]
                elif it[0] in ("call", "tail"):
                    edges[a].add(it[1])
        info[a] = (blocks, w, restored, fd["address"])
        flags[a] = entry_reads_flags(md, img, base, fd)

    # mods: what each writes, its callees' mods, less what it restores
    mods = {a: v[1] for a, v in fixed.items()}
    for a, (blocks, w, restored, entry) in info.items():
        mods[a] = (w | ESP) & ~restored | ESP
    callers = collections.defaultdict(set)
    for a, ts in edges.items():
        for t in ts:
            callers[t].add(a)
    work = collections.deque(info); queued = set(info)
    while work:
        a = work.popleft(); queued.discard(a)
        m = mods[a]
        for t in edges[a]:
            m |= mods[t]
        m = (m & ~info[a][2]) | ESP
        if m != mods[a]:
            mods[a] = m
            for c in callers[a]:
                if c in info and c not in queued:
                    work.append(c); queued.add(c)

    # reads: liveness on entry, to a fixpoint over the call graph (from nothing up)
    reads = {a: v[0] for a, v in fixed.items()}
    for a in info:
        reads[a] = ESP
    eff_of = lambda t: (reads[t], mods[t])
    work = collections.deque(info); queued = set(info)
    while work:
        a = work.popleft(); queued.discard(a)
        blocks, w, restored, entry = info[a]
        r = liveness(blocks, entry, reads, mods[a], eff_of) | ESP
        if r != reads[a]:
            reads[a] = r
            for c in callers[a]:
                if c in info and c not in queued:
                    work.append(c); queued.add(c)
    # writeback: the registers whose GLOBAL may change while the function runs (its own mods, every global its
    # direct callees write back, and what it stores for them). A function returns with exactly these written back, so for every other register
    # the global on return is the global on entry -- which an indirect caller or a native caller (they reload all
    # eight) relies on. Writing back only mods was wrong: a function that saves and restores esi left behind the esi
    # an inner call had written, and an indirect caller picked it up (the CRT's initializer loop crashed at start).
    # It also writes back every register it stores into the globals itself: a narrowed call stores the callee's
    # reads (a function that saves esi, changes it and passes it to a callee left the changed esi behind), and a
    # direct tail jump (RECOMP_ITAIL) stores all eight.
    wb = dict(mods)
    tails = {a for a, v in info.items() if any(it[0] == "tail" for items, _, _ in v[0].values() for it in items)}
    for a in tails:
        wb[a] = ALL
    work = collections.deque(info); queued = set(info)
    while work:
        a = work.popleft(); queued.discard(a)
        v = wb[a]
        for t in edges[a]:
            v |= wb[t] | reads[t]
        if v != wb[a]:
            wb[a] = v
            for c in callers[a]:
                if c in info and c not in queued:
                    work.append(c); queued.add(c)
    return {a: (reads[a], mods[a], flags[a], wb[a]) for a in reads}, edges


def strip_saves(md, img, base, fd, blocks, saves, hooks, lifted, special):
    """The entry block again, with the saving pushes counted as touching esp only."""
    items, succ, insns = blocks[fd["address"]]
    out, use, dfn = [], 0, 0
    starts = set(blocks)
    for ins in insns:
        m = ins.mnemonic
        rd, wr = ins.regs_access()
        u = d = 0
        for reg in rd:
            u |= CANON.get(ins.reg_name(reg), 0)
        for reg in wr:
            n = ins.reg_name(reg)
            bit = CANON.get(n, 0)
            d |= bit
            if bit and n not in FULL32:
                u |= bit
        if ins.address in saves:
            u, d = ESP, ESP
        tgt = None
        if m == "call" or m.startswith("j") or m.startswith("loop"):
            op = ins.operands[0] if ins.operands else None
            tgt = (op.imm & 0xFFFFFFFF) if op is not None and op.type == X.X86_OP_IMM else None
        if m == "call":
            use |= u & ~dfn & ~ESP; dfn |= d & ~ESP
            out.append(("seg", use | ESP, dfn)); use = dfn = 0
            out.append(("call", tgt))
            continue
        use |= u & ~dfn; dfn |= d
        if m in ("ret", "retn"):
            out.append(("seg", use, dfn)); use = dfn = 0
            out.append(("ret",))
        elif m == "jmp" and tgt is not None and tgt not in starts:
            out.append(("seg", use, dfn)); use = dfn = 0
            out.append(("tail", tgt))
    if use or dfn:
        out.append(("seg", use, dfn))
    blocks = dict(blocks)
    blocks[fd["address"]] = (out, succ, insns)
    return blocks


def entry_reads_flags(md, img, base, fd):
    """Conservative: True unless the entry block sets all six flags before anything reads them."""
    entry = next((b for b in fd["blocks"] if b[0] == fd["address"]), None)
    if entry is None:
        return True
    s, e = entry[0], entry[1]
    for ins in md.disasm(img[s - base:e - base], s):
        ef = ins.eflags
        if ef & TEST:
            return True
        if ins.mnemonic in KILL_WHITELIST and all(ef & WRITE[f] for f in STATUS):
            return False
        if ins.mnemonic in ("call", "ret", "retn", "jmp") or ins.mnemonic.startswith("j") or ins.mnemonic.startswith("loop"):
            return True
    return True


def main():
    exe, catalog = sys.argv[1], sys.argv[2]
    out = sys.argv[3] if len(sys.argv) > 3 else None
    eff, edges = analyse(exe, catalog)
    n = len(eff)
    narrow_r = sum(1 for r, m, f, w in eff.values() if r != ALL)
    narrow_m = sum(1 for r, m, f, w in eff.values() if m != ALL)
    noflag = sum(1 for r, m, f, w in eff.values() if not f)
    sites = sum(len(t) for t in edges.values())
    bits = lambda v: bin(v).count("1")
    saved = sum((8 - bits(eff[t][0])) + (8 - bits(eff[t][1])) for ts in edges.values() for t in ts)
    print(f"{n} functions: reads narrowed {narrow_r} ({100 * narrow_r / n:.0f} %), mods narrowed {narrow_m} "
          f"({100 * narrow_m / n:.0f} %), flags not read on entry {noflag} ({100 * noflag / n:.0f} %)")
    print(f"{sites} direct call edges; register transfers saved per edge on average {saved / max(sites, 1):.1f} of 16")
    if out:
        json.dump({f"{a:08X}": [r, m, int(f), w] for a, (r, m, f, w) in eff.items()}, open(out, "w"))
        print(f"[*] wrote {out}")


if __name__ == "__main__":
    main()
