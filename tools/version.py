"""Print the release tag or the short commit ID for the boot banners."""

import os
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parents[1]


def version():
    # A release job knows which tag triggered it, even if HEAD has several.
    if tag := os.environ.get("SECTORZERO_TAG"):
        return tag

    if (ROOT / ".git").exists():
        info = subprocess.check_output(
            ["git", "log", "-1", "--no-show-signature", "--no-color", "--decorate=short", "--format=%h %D"],
            cwd=ROOT,
            text=True,
        ).strip()
    else:
        # git archive expands the same format in VERSION for builds without .git.
        info = (ROOT / "VERSION").read_text().strip()
        if info.startswith("$Format:"):
            return "unknown"

    commit, _, refs = info.partition(" ")
    for ref in refs.split(", "):
        if ref.startswith("tag: "):
            return ref[5:]
    return commit


if __name__ == "__main__":
    # Make the label safe for the compiler's quoted string argument.
    print(re.sub(r"[^A-Za-z0-9._+/-]", "-", version()))
