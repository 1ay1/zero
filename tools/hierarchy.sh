#!/bin/sh
# zero -> maya -> jaal, strictly. zero's code and build name maya, never
# jaal: the runtime comes through <maya/runtime.hpp> and maya::runtime.
# Comments may name jaal (that's how a reader finds the seam); code may not.
# Run from the repo root; CI runs it.
status=0
hits=$(grep -rnE '#[[:space:]]*include[[:space:]]*<jaal/|\bjaal::' src include tests --include='*.cpp' --include='*.hpp' \
    | grep -vE '^[^:]+:[0-9]+:[[:space:]]*//' | sed 's://.*$::' | grep -E 'jaal' || true)
if [ -n "$hits" ]; then
    echo "zero names jaal directly (use maya's names, <maya/runtime.hpp>):"
    echo "$hits"
    status=1
fi
if grep -nE 'jaal::' CMakeLists.txt cmake/*.cmake tests/CMakeLists.txt | grep -v '^\s*#' | grep -v 'JAAL_BUILD_TESTS'; then
    echo "zero's build links jaal directly (link maya::runtime)"
    status=1
fi
[ $status -eq 0 ] && echo "ok  zero -> maya -> jaal"
exit $status
