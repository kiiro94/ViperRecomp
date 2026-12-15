#!/bin/sh
# ViperRecomp's version (make print-version; checked between multiplayer players, runtime/net.c): the newest released
# version in CHANGELOG.md, plus "-dev.<commit>" while it lists unreleased changes.
v=$(sed -n 's/^## \[\([0-9][^]]*\)\].*/\1/p' CHANGELOG.md | head -1)
if awk '/^## \[Unreleased\]/{u=1;next} /^## \[/{u=0} u&&NF{f=1} END{exit !f}' CHANGELOG.md; then
    c=$(git rev-parse --short HEAD 2>/dev/null)
    v="$v-dev${c:+.$c}"
fi
echo "${v:-unknown}"
