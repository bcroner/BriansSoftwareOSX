#!/usr/bin/env python3
import os
import sys

REQUIRED = "SPDX-License-Identifier: AGPL-3.0-or-later"
EXTS = {".c", ".cc", ".cpp", ".h", ".hpp", ".m", ".mm", ".s", ".S"}
EXCLUDE_DIRS = {".git", "build", "ThirdParty"}

missing = []
for root, dirs, files in os.walk("."):
    dirs[:] = [d for d in dirs if d not in EXCLUDE_DIRS]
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
