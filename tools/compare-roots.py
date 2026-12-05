#!/usr/bin/env python3
"""Compares two guest roots file by file: what only one has, and what differs.

usage: compare-roots.py <root> <other root> [--all]
For checking a root made again from build products (tools/build-root.sh) against the one a release
shipped. Prints counts and, by top directory, the first paths of each kind; --all prints every path.
Links are compared by their targets, files by their bytes.
"""
import hashlib
import os
import sys


def entries(root):
    found = {}
    for directory, names, files in os.walk(root):
        for name in files + [name for name in names if os.path.islink(os.path.join(directory, name))]:
            path = os.path.join(directory, name)
            relative = os.path.relpath(path, root)
            if os.path.islink(path):
                found[relative] = "link " + os.readlink(path)
            else:
                digest = hashlib.sha256()
                with open(path, "rb") as file:
                    while block := file.read(1 << 20):
                        digest.update(block)
                found[relative] = "%d %s" % (os.path.getsize(path), digest.hexdigest())
    return found


def main():
    arguments = [argument for argument in sys.argv[1:] if not argument.startswith("--")]
    if len(arguments) != 2:
        sys.exit(__doc__)
    everything = "--all" in sys.argv
    one, other = entries(arguments[0]), entries(arguments[1])
    kinds = {
        "only in " + arguments[0]: sorted(set(one) - set(other)),
        "only in " + arguments[1]: sorted(set(other) - set(one)),
        "different": sorted(path for path in set(one) & set(other) if one[path] != other[path]),
    }
    print("%d files and links in %s, %d in %s, %d the same" %
          (len(one), arguments[0], len(other), arguments[1], sum(one[path] == other.get(path) for path in one)))
    for kind, paths in kinds.items():
        print("\n%s: %d" % (kind, len(paths)))
        groups = {}
        for path in paths:
            groups.setdefault("/".join(path.split("/")[:2]), []).append(path)
        for group, members in sorted(groups.items(), key=lambda item: -len(item[1])):
            print("  %s: %d" % (group, len(members)))
            for path in members if everything else members[:4]:
                print("    " + path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
