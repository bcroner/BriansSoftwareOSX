#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Fails if one of this project's own source files lacks the AGPL SPDX header."""
import os
import sys

os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

REQUIRED = "SPDX-License-Identifier: AGPL-3.0-or-later"
EXTS = {".py", ".sh", ".ld", ".c", ".cc", ".cpp", ".h", ".hpp", ".m", ".mm", ".s", ".S"}
EXCLUDE_DIRS = {".git", "build", "ThirdParty", "deps"}  # deps/ are separate projects

missing = []
for root, dirs, files in os.walk("."):
    dirs[:] = [d for d in dirs if d not in EXCLUDE_DIRS and not d.startswith("build")]
    for f in files:
        if os.path.splitext(f)[1] in EXTS:
            path = os.path.join(root, f)
            with open(path, "r", encoding="utf-8", errors="ignore") as fp:
                head = "".join([fp.readline() for _ in range(5)])
                if REQUIRED not in head:
                    missing.append(path)

if missing:
    print("Missing SPDX AGPL-3.0-or-later header in:")
    for m in missing:
        print(f"  - {m}")
    sys.exit(1)

print("All source files verified with AGPL-3.0-or-later SPDX headers.")
