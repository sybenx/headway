#!/usr/bin/env python3
"""Read or update the text on Headway's page in the Pebble store.

    python3 tools/store.py         # show what the page says now
    python3 tools/store.py push    # send the Title and Description from store-listing.md

No release needed, and nothing else on the page changes. push saves the old
text in build/ first. The work is done by `pebble app-update`, which came with
pebble-tool 5.5; uvx fetches that copy, and the installed tool is left as is.
New screenshots go up with a release: see OPERATING.md.
"""
import json
import os
import subprocess
import sys
import time

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
PEBBLE = ["uvx", "-q", "--from", "pebble-tool>=5.5.1", "pebble", "app-update"]


def section(name):
    """The body of a '## name' section, paragraphs joined onto one line each."""
    text = open(os.path.join(ROOT, "store-listing.md")).read()
    body = text[text.index("## " + name + "\n"):].split("\n", 1)[1].split("\n## ")[0]
    return "\n\n".join(" ".join(p.split()) for p in body.strip().split("\n\n"))


def pebble(*args):
    r = subprocess.run(PEBBLE + list(args), cwd=ROOT, capture_output=True, text=True, timeout=180)
    if r.returncode:
        sys.exit("The store said no:\n" + (r.stderr or r.stdout).strip()[-600:])
    return r.stdout


def page():
    return json.loads(pebble())


def main():
    now = page()
    if sys.argv[1:] == ["push"]:
        want = {"title": section("Title"), "description": section("Description")}
        if not all(want.values()):
            sys.exit("store-listing.md has no title or no description; nothing sent.")
        if all(now[k] == v for k, v in want.items()):
            return print("The page already says this.")
        os.makedirs(os.path.join(ROOT, "build"), exist_ok=True)
        saved = os.path.join(ROOT, "build", time.strftime("store-text-before-%Y%m%d-%H%M%S.json"))
        json.dump({k: now[k] for k in want}, open(saved, "w"), indent=1)
        pebble("--name", want["title"], "--description", want["description"])
        now = page()
        if any(now[k] != v for k, v in want.items()):
            sys.exit("Sent, but the page doesn't match. The old text is in " + os.path.relpath(saved))
        print("Updated. The old text is in", os.path.relpath(saved), "\n")
    elif sys.argv[1:]:
        sys.exit(__doc__)
    print(now["title"], "\n\n" + now["description"], sep="")


main()
