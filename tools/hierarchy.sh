#!/bin/sh
# zero -> maya -> jaal, strictly. zero's code and build name maya, never
# jaal: the runtime comes through <maya/runtime.hpp> and maya::runtime, and
# jaal is configured by maya, not by zero. Any jaal name counts -- an
# include, jaal::, a namespace alias, a JAAL_ option or macro, a jaal
# target. Comments may name jaal (that's how a reader finds the seam);
# code may not. Run from the repo root; CI runs it.
status=0
# C++: strip // comments, then any jaal/JAAL_ token is a leak
hits=$(grep -rnE '\bjaal\b|\bJAAL_' src include tests --include='*.cpp' --include='*.hpp' \
    | awk -F: '{ line=$0; code=substr(line, length($1)+length($2)+3); sub(/\/\/.*$/, "", code); if (code ~ /(^|[^A-Za-z0-9_])(jaal([^A-Za-z0-9_]|$)|JAAL_)/) print line }' || true)
if [ -n "$hits" ]; then
    echo "zero names jaal directly (use maya's names, <maya/runtime.hpp>):"
    echo "$hits"
    status=1
fi
# CMake: strip # comments, then any jaal/JAAL_ token is a leak
cm=$(grep -nE 'jaal|JAAL' CMakeLists.txt cmake/*.cmake tests/CMakeLists.txt 2>/dev/null \
    | awk -F: '{ code=$0; sub(/^[^:]+:[0-9]+:/, "", code); sub(/#.*$/, "", code); if (code ~ /jaal|JAAL/) print $0 }' || true)
if [ -n "$cm" ]; then
    echo "zero's build names jaal directly (link maya::runtime; maya configures jaal):"
    echo "$cm"
    status=1
fi
[ $status -eq 0 ] && echo "ok  zero -> maya -> jaal"
exit $status
