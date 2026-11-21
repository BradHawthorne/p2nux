#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The deepest stack a program's call graph can reach, held to a limit.

    stack_bound.py --limit BYTES [--entry main] [--bound NAME=FRAMES ...] [--via NAME ...] \
        prog-*.ci prog.objdump

/init runs every shell and every applet on an 8 KiB stack (build.sh links it with -z stack-size=8192),
and a noMMU stack that overflows writes into whatever lies below it. build.sh runs this on /init.

The .ci files are gcc's -fcallgraph-info=su output: each function the program's own sources define,
its frame after inlining, and its direct calls. A function with no .ci entry (the C library, compiler
helpers) takes its frame from its prologue in the linked, unstripped program's `objdump -d -t` listing
(pushed registers and `sub sp`) and its calls from its `bl` and tail `b` instructions; symbol aliases
(setenv and __GI_setenv) are joined through the symbol table.

Recursion must be bounded by the code and named with --bound NAME=FRAMES, the most frames of NAME one
stack can hold (NAME as --indirect's SITE); any other cycle fails the check, as does an indirect call in the program's own code
unless --indirect SITE=TARGET,... names every function it can reach (a SITE or TARGET without GCC's clone
suffix is its one clone), or --unset SITE=SETTER,... names the
functions that store its pointer and none of them is linked (the pointer is never set, so the call is never
made); the program's own code is the .ci's functions the link kept (a function --gc-sections dropped is never
called).
The library's indirect calls cannot be followed and are listed. Exit status: 0 within the limit, 1 over
it, 2 when the graph cannot be bounded.
"""
import argparse
import re
import sys
from functools import lru_cache


def load_ci(paths):
    """{qualified name: frame}, {qualified name: set(callee names as written)}, {bare name: qualified}."""
    frames, calls, defined = {}, {}, {}
    for path in paths:
        text = open(path, encoding="utf-8", errors="replace").read()
        for m in re.finditer(r'node:\s*\{\s*title:\s*"([^"]+)"\s*label:\s*"([^"]*)"', text):
            title, label = m.group(1), m.group(2)
            size = re.search(r"\\n(\d+) bytes \((static|dynamic[^)]*)\)", label)
            if not size:
                continue        # a callee declared here, defined elsewhere
            if size.group(2) != "static":
                raise SystemExit(f"stack_bound: {title}: a frame of run-time size ({size.group(2)})")
            key = title.rsplit("/", 1)[-1]      # file.c:name for a static function, the bare name otherwise
            frames[key] = int(size.group(1))
            defined.setdefault(key.split(":", 1)[-1], []).append(key)
        for m in re.finditer(r'edge:\s*\{\s*sourcename:\s*"([^"]+)"\s*targetname:\s*"([^"]+)"', text):
            src, dst = m.group(1).rsplit("/", 1)[-1], m.group(2)
            calls.setdefault(src, set()).add(dst.rsplit("/", 1)[-1] if "/" in dst else dst)
    return frames, calls, defined


def load_objdump(path):
    """Library functions: {label: frame}, {label: set(callee labels)}, {symbol: label}, {label: indirect}."""
    text = open(path, encoding="utf-8", errors="replace").read()
    addr_label = {int(a, 16): name for a, name in re.findall(r"^([0-9a-f]+) <([^>]+)>:$", text, re.M)}
    alias = {}
    symbol = r"^([0-9a-f]+) [lgw ]+\s*[dDFfO ]*F \S+\s+[0-9a-f]+\s+(?:\.hidden\s+)?(\S+)$"
    for a, name in re.findall(symbol, text, re.M):
        if int(a, 16) in addr_label:
            alias[name] = addr_label[int(a, 16)]
    for label in addr_label.values():
        alias.setdefault(label, label)
    frames, calls, indirect = {}, {}, set()
    for m in re.finditer(r"^[0-9a-f]+ <([^>]+)>:\n(.*?)(?=^\n|^[0-9a-f]+ <|\Z)", text, re.M | re.S):
        label, body = m.group(1), m.group(2).splitlines()
        size = 0
        for line in body[:16]:
            p = re.search(r"\t(?:push|stmdb)(?:\.w)?\s+(?:sp!,\s*)?\{([^}]*)\}", line)
            if p:
                size += 4 * len([r for r in p.group(1).split(",") if r.strip()])
            v = re.search(r"\tvpush\s+\{([^}]*)\}", line)
            if v:
                for r in v.group(1).split(","):
                    lo_hi = re.findall(r"\d+", r)
                    size += 8 * (int(lo_hi[1]) - int(lo_hi[0]) + 1 if len(lo_hi) == 2 else 1)
            s = re.search(r"\tsub(?:w|\.w)?\s+sp,\s*(?:sp,\s*)?#(\d+)", line)
            if s:
                size += int(s.group(1))
        frames[label] = size
        for line in body:
            c = re.search(r"\t(?:bl|blx|b|b\.w)\s+[0-9a-f]+ <([^>+]+)>", line)
            if c and c.group(1) != label:
                calls.setdefault(label, set()).add(c.group(1))
            elif re.search(r"\t(?:blx|bx)\s+r\d+", line) and not re.search(r"\tbx\s+lr", line):
                indirect.add(label)
    return frames, calls, alias, indirect


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--limit", type=int, required=True)
    ap.add_argument("--entry", default="main")
    ap.add_argument("--bound", action="append", default=[], metavar="NAME=FRAMES")
    ap.add_argument("--via", action="append", default=[], metavar="NAME",
                    help="also show the deepest path through NAME")
    ap.add_argument("--indirect", action="append", default=[], metavar="SITE=TARGET[,TARGET...]",
                    help="the functions an indirect call in SITE (the program's own) can reach; the caller keeps the "
                         "list whole (it reads them from the calls that hand SITE its pointer)")
    ap.add_argument("--unset", action="append", default=[], metavar="SITE=SETTER[,SETTER...]",
                    help="an indirect call in SITE through a pointer only SETTERs store: none of them may be linked, "
                         "and then the call is never made (the caller names every setter)")
    ap.add_argument("--unassigned", action="append", default=[], metavar="SITE",
                    help="an indirect call in SITE through a record's field no source of the program assigns: never "
                         "made (the caller reads every source for an assignment and names the site when it finds none)")
    ap.add_argument("inputs", nargs="+")
    args = ap.parse_args()

    ci = [p for p in args.inputs if p.endswith(".ci")]
    dump = [p for p in args.inputs if not p.endswith(".ci")]
    if not ci or len(dump) != 1:
        ap.error("the .ci files and one objdump listing")
    frames, calls, defined = load_ci(ci)
    lib_frames, lib_calls, alias, lib_indirect = load_objdump(dump[0])

    # one graph: our functions by file:name, the library's by its disassembly label. The program's own code is what
    # the link kept: a function --gc-sections dropped (one the program never calls) runs no call, indirect or not
    graph, frame = {}, {}
    ours = {k for k in frames if k.split(":", 1)[-1] in alias}

    def resolve(name):
        """A callee as the .ci wrote it: a static function by its file-qualified title, anything else bare."""
        if ":" in name or name in frames:
            return name
        if name.startswith("__indirect_call"):
            return "<indirect>"
        if len(defined.get(name, [])) == 1:
            return defined[name][0]
        return alias.get(name, name)

    for key, size in frames.items():
        frame[key] = size
        graph[key] = {resolve(c) for c in calls.get(key, ())}
    for label, size in lib_frames.items():
        if label not in frame:
            frame[label] = size
            graph[label] = {alias.get(c, c) for c in lib_calls.get(label, ())}
    def ours_named(name):
        """one function of the program's own code, by its file-qualified title or a bare name defined once; a name
        without the suffixes GCC gives a clone (.isra.0, .constprop.0, .part.0) is its one clone, whose name the
        compiler picks, not the source"""
        if name in frames:
            return name
        if len(defined.get(name, [])) == 1:
            return defined[name][0]
        clones = [t for t in frames if re.fullmatch(re.escape(name) + r"(\.(isra|constprop|part)\.\d+)+", t)]
        return clones[0] if len(clones) == 1 else None

    bounds = {}
    for b in args.bound:
        name, n = b.split("=")
        if ours_named(name):
            bounds[ours_named(name)] = int(n)
        elif name in alias and alias[name] in frame:
            bounds[alias[name]] = int(n)        # a library function
        else:
            print(f"stack_bound: --bound {name}: not one function of the program")
            return 2
    entry = defined.get(args.entry, [args.entry])[0]

    for spec in args.indirect:
        site, _, targets = spec.partition("=")
        key = ours_named(site)
        callees = [ours_named(t) for t in targets.split(",") if t]
        if key is None or not callees or None in callees:
            print(f"stack_bound: --indirect {spec}: not functions of the program")
            return 2
        if "<indirect>" not in graph.get(key, ()):
            print(f"stack_bound: --indirect {spec}: {site} makes no indirect call")
            return 2
        graph[key] = (graph[key] - {"<indirect>"}) | set(callees)

    for spec in args.unset:
        site, _, setters = spec.partition("=")
        key = ours_named(site)
        names = [t for t in setters.split(",") if t]
        if key is None or not names:
            print(f"stack_bound: --unset {spec}: not a function of the program and its setters")
            return 2
        if "<indirect>" not in graph.get(key, ()):
            print(f"stack_bound: --unset {spec}: {site} makes no indirect call")
            return 2
        linked = [t for t in names if t in alias]
        if linked:
            print(f"stack_bound: --unset {spec}: {', '.join(linked)} linked: the pointer can be set, name its targets")
            return 2
        graph[key] = graph[key] - {"<indirect>"}

    for site in args.unassigned:
        key = ours_named(site)
        if key is None:
            print(f"stack_bound: --unassigned {site}: not a function of the program")
            return 2
        if "<indirect>" not in graph.get(key, ()):
            print(f"stack_bound: --unassigned {site}: {site} makes no indirect call")
            return 2
        graph[key] = graph[key] - {"<indirect>"}

    bad = [f for f in ours if "<indirect>" in graph.get(f, ())]
    if bad:
        print("stack_bound: indirect calls in the program's own code:", ", ".join(sorted(bad)))
        return 2

    # every cycle must pass through a bounded function
    state, cycles = {}, []
    sys.setrecursionlimit(100000)

    def visit(f, path):
        state[f] = 1
        path.append(f)
        for t in sorted(graph.get(f, ())):
            if t in bounds or t == "<indirect>":
                continue
            if state.get(t) == 1:
                cycles.append(path[path.index(t):] + [t])
            elif not state.get(t):
                visit(t, path)
        path.pop()
        state[f] = 2

    visit(entry, [])
    for b in bounds:
        if not state.get(b):
            visit(b, [])
    if cycles:
        for c in cycles[:8]:
            print("stack_bound: recursion with no --bound:", " -> ".join(c))
        return 2

    @lru_cache(None)
    def deepest(f, budget, via):
        """(bytes, path) of the deepest stack from f; with via, only paths through it (None if none)."""
        if via and f == via:
            via = None
        best = None
        for t in graph.get(f, ()):
            if t == "<indirect>":
                continue
            left = dict(budget)
            if t in left:
                if not left[t]:
                    continue
                left[t] -= 1
            r = deepest(t, tuple(sorted(left.items())), via)
            if r and (best is None or r[0] > best[0]):
                best = r
        if best is None:
            return None if via else (frame.get(f, 0), (f,))
        return (frame.get(f, 0) + best[0], (f,) + best[1])

    budget = dict(bounds)
    if entry in budget:
        budget[entry] -= 1
    budget = tuple(sorted(budget.items()))

    def show(title, r):
        total, path = r
        print(f"{title}: {total} bytes (limit {args.limit})")
        runs = []
        for f in path:
            if runs and runs[-1][0] == f:
                runs[-1][1] += 1
            else:
                runs.append([f, 1])
        for f, n in runs:
            where = "" if f in ours else "  (library, from its prologue)"
            print(f"  {frame.get(f, 0):6}{' x' + str(n) if n > 1 else '':5} {f.split(':', 1)[-1]}{where}")

    worst = deepest(entry, budget, None)
    show("deepest stack", worst)
    for v in args.via:
        key = defined.get(v, [alias.get(v, v)])[0]
        r = deepest(entry, budget, key)
        if r:
            show(f"deepest through {v}", r)
    reach = set()

    def walk(f):
        if f in reach:
            return
        reach.add(f)
        for t in graph.get(f, ()):
            walk(t)

    walk(entry)
    # the program's own functions are the .ci's, whose indirect calls are followed or fail the check above; a
    # `bx rN` in their code is a switch's jump table, not a call
    blind = sorted(f for f in reach if f in lib_indirect and f not in frames)
    if blind:
        print("library functions reached that call through a pointer (not followed):", ", ".join(blind))
    print("bounded recursion:", ", ".join(f"{k.split(':', 1)[-1]} x{n}" for k, n in sorted(bounds.items())))
    if worst[0] > args.limit:
        print(f"stack_bound: {worst[0]} bytes is over the limit of {args.limit}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
