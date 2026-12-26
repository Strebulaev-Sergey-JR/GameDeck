"""Puts what the passes of the comparison said into tables. Usage: table.py LOG..."""
import collections
import pathlib
import sys

for path in map(pathlib.Path, sys.argv[1:]):
    starts, first, later, results = {}, {}, {}, {}
    frames, memory = collections.defaultdict(list), collections.defaultdict(list)
    for line in path.read_text(errors="replace").splitlines():
        words = line.split()
        if words[:1] != ["result"]:
            continue
        way, program, kind, rest = words[1], words[2], words[3], words[4:]
        if kind == "start":
            starts[way] = min(starts.get(way, 1e9), float(rest[0]))
        elif kind == "turn":
            first[way, rest[0]] = min(first.get((way, rest[0]), 1e9), float(rest[1]))
            later[way, rest[0]] = min(later.get((way, rest[0]), 1e9), float(rest[2]))
            if results.setdefault(rest[0], rest[3]) != rest[3]:
                print(f"the results of {rest[0]} differ: {results[rest[0]]} and {rest[3]}")
        elif kind == "memory":
            memory[way, program].append(int(rest[0]))
        else:
            frames[program, kind, way].append([float(one) for one in rest])
    print(f"\n==== {path.stem}")
    if starts:
        print("start, best of all, ms: " + ", ".join(f"{way} {time:.1f}" for way, time in starts.items()))
    if later:
        print(f"{'best of all, ms':16}{'first':>10}{'ours':>10}{'prepared':>10}{'later':>12}{'ours':>10}{'times':>8}")
    for name in dict.fromkeys(name for _, name in later):
        theirs, ours = later.get(("theirs", name)), later.get(("ours", name))
        shown = [first.get((way, name), float("nan")) for way in ("theirs", "ours", "ours-prepared")]
        if theirs and ours:
            print(f"{name:16}{shown[0]:10.3f}{shown[1]:10.3f}{shown[2]:10.3f}{theirs:12.4f}{ours:10.4f}{theirs / ours:8.2f}")
    print(f"{'frames, ms':32}{'passes':>7}{'median':>8}{'99.9%':>9}{'longest of each pass':>34}{'collections':>13}{'most MB':>9}")
    for (program, kind, way), all_of_them in sorted(frames.items()):
        longest = " ".join(f"{one[3]:.1f}" for one in all_of_them)
        rounds = f"{min(one[4] for one in all_of_them):.0f}-{max(one[4] for one in all_of_them):.0f}"
        print(f"{program + ' ' + kind + ' ' + way:32}{len(all_of_them):7}{min(one[0] for one in all_of_them):8.3f}{max(one[2] for one in all_of_them):9.3f}{longest:>34}{rounds:>13}{max(memory[way, program], default=0):9}")
