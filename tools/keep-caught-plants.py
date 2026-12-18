#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Shape CPU.
#
# Ghoti.io Shape CPU is free software: you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License version 3 as
# published by the Free Software Foundation.
"""Keep the generated plants a sweep was seen to catch (story 13b).

    python3 tools/keep-caught-plants.py [--merge HELD.json] [--extra-catchers tools/extra-catchers.json] CANDIDATES.json PLANTED.log... > tools/render-plants.json

With ``--merge HELD.json`` the candidates are the ones that tools/gen-render-plants.py --new wrote, and the output is HELD.json's
entries followed by the candidates that were caught; write it to a new file and move that over HELD.json, since the shell
empties a redirect's target before this reads it.

CANDIDATES.json is what tools/gen-render-plants.py wrote; each PLANTED.log is
the output of a `make check-planted` that ran them.  A candidate is kept when a
log says `ok` for its id; one that did not compile, or that no test caught, is
not (check-planted.py's docstring says why each survivor cannot be seen).

A sweep run with ``PLANT_ALL_TESTS=1`` also says when a candidate was caught only by a test that is not in its list (``caught by T [not in its
list]``); with ``--extra-catchers FILE`` (tools/extra-catchers.json) each such test is added to that file under the candidate's id, so that the
plain sweep sees the plant caught, and the file is rewritten in place.
"""
import json
import re
import sys


def main():
    args = sys.argv[1:]
    held = []
    if args[:1] == ["--merge"] and len(args) >= 2:
        held = json.load(open(args[1]))
        args = args[2:]
    extra_file = None
    if args[:1] == ["--extra-catchers"] and len(args) >= 2:
        extra_file = args[1]
        args = args[2:]
    if len(args) < 2:
        sys.exit(__doc__)
    candidates = json.load(open(args[0]))
    caught = set()
    others = {}
    for log in args[1:]:
        for line in open(log):
            m = re.match(r"ok\s+(\S+)\s+caught by", line)
            if m:
                caught.add(m.group(1))
                n = re.search(r"(\w+) \[not in its list\]", line)
                if n:
                    others.setdefault(m.group(1), []).append(n.group(1))
    kept = [c for c in candidates if c[0] in caught]
    if extra_file:
        with open(extra_file) as f:
            text = f.read()
        extra = json.loads(text)
        added = 0
        for c in kept:
            for t in others.get(c[0], []):
                if t not in extra.setdefault(c[0], []):
                    extra[c[0]].append(t)
                    added += 1
        with open(extra_file, "w") as f:
            f.write(json.dumps(extra, indent=1) + ("\n" if text.endswith("\n") else ""))
        print("added %d catchers to %s" % (added, extra_file), file=sys.stderr)
    json.dump(held + kept, sys.stdout, indent=0)
    sys.stdout.write("\n")
    print("kept %d of %d candidates%s" % (len(kept), len(candidates), " (and %d held)" % len(held) if held else ""), file=sys.stderr)


if __name__ == "__main__":
    main()
