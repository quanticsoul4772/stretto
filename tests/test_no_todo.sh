#!/bin/bash
# No unfinished-work markers in the code (specs/001 T065, Constitution
# VII). Specs and docs may talk about them; code, scripts and workflows
# may not contain one. Usage: test_no_todo.sh [git checkout]
set -u
cd "${1:-$(dirname "$0")/..}" || exit 1
if ! git rev-parse --is-inside-work-tree > /dev/null 2>&1; then
    echo "SKIP: not a git checkout; no-marker check skipped"
    exit 0
fi
# Split so that this file does not match itself.
a=TO; b=FIX
if git grep -nIwE "${a}DO|${b}ME" -- '*.c' '*.h' '*.zig' '*.sh' '*.py' \
        '*.yml' Makefile completions ':!.specify' ':!.claude'; then
    echo "FAIL: unfinished-work marker in the code (above)"
    exit 1
fi
echo "PASS: no unfinished-work markers in the code"
