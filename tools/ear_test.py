"""Say the listening-test phrases one line at a time.

    .venv/bin/python tools/ear_test.py [sc02say options] [--file FILE]

Enter: the next line.  r: say this one again.  b: back a line.  q: stop.  Any sc02say voice options (--pitch 70, --tone 218,
--lowpass 3000, --intonation 0 ...) are passed on.  The default file is ear_test.txt next to this script; lines starting
with # are shown as notes and not spoken.
"""
import os
import sys

import sc02py


def main(argv):
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ear_test.txt")
    if "--file" in argv:
        i = argv.index("--file")
        if i + 1 >= len(argv):
            sys.exit("--file needs a file name")
        path = argv[i + 1]
        del argv[i:i + 2]
    with open(path, encoding="utf-8") as f:
        lines = [l.rstrip("\n") for l in f]
    items = []                                              # (notes shown before it, the phrase)
    notes = []
    if any(l.startswith("# ---") for l in lines):            # a header before the first section: how to run it
        while not lines[0].startswith("# ---"):
            lines.pop(0)
    for l in lines:
        if l.startswith("#"):
            notes.append(l)
        elif l.strip():
            items.append((notes, l.strip()))
            notes = []
    i = 0
    print("Enter: next   r: again   b: back   q: stop\n")
    while 0 <= i < len(items):
        notes, phrase = items[i]
        for n in notes:
            print(n)
        print("%2d/%d  %s" % (i + 1, len(items), phrase), flush=True)
        if sc02py._main(argv + [phrase]):
            sys.exit(1)                                     # a bad option: sc02say has said why
        try:
            key = input("  > ").strip().lower()
        except (EOFError, KeyboardInterrupt):
            print()
            break
        if key == "q":
            break
        if key == "r":
            continue
        if key == "b":
            i = max(0, i - 1)
            continue
        i += 1


if __name__ == "__main__":
    main(sys.argv[1:])
