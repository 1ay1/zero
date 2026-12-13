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
# Concurrency is the runtime's: zero's code (src/, include/) starts no thread
# and takes no lock of its own -- background work is a maya Cmd::task, which
# jaal runs, checks and joins. (tests/ drive processes and may.)
conc=$(grep -rnE 'std::(thread|jthread|mutex|recursive_mutex|shared_mutex|timed_mutex|condition_variable(_any)?|async|lock_guard|unique_lock|scoped_lock|shared_lock)\b|\bpthread_(create|mutex_|cond_)' src include \
    --include='*.cpp' --include='*.hpp' \
    | awk -F: '{ code=$0; sub(/^[^:]+:[0-9]+:/, "", code); sub(/\/\/.*$/, "", code); if (code ~ /std::|pthread_/) print $0 }' || true)
if [ -n "$conc" ]; then
    echo "zero runs threads or locks itself (use a maya Cmd::task; jaal owns concurrency):"
    echo "$conc"
    status=1
fi
# ...and the event loops never wait by hand: the client's and the server's
# hosts and programs start processes through maya (platform::native_process,
# whose exit the loop watches), time things with Cmd::after / Sub::every,
# and wait for nothing -- no fork/waitpid(..., 0)/sleep/poll of their own.
# (One-shot commands before any loop -- src/sys, oneshot, remote -- may.)
loops="src/client/client.cpp $(ls src/client/program*.cpp | tr '\n' ' ')src/client/outer.cpp src/server/program.cpp"
waits=$(grep -nE '::(fork|vfork|poll|select|sleep|usleep|nanosleep)\(|::waitpid\([^;]*, *0\)|sleep_ms\(|this_thread' $loops \
    | awk -F: '{ code=$0; sub(/^[^:]+:[0-9]+:/, "", code); sub(/\/\/.*$/, "", code); if (code ~ /fork|poll|select|sleep|waitpid|this_thread/) print $0 }' || true)
if [ -n "$waits" ]; then
    echo "zero's event loop starts or waits on something by hand (use maya: native_process, Cmd::after, cx.watch):"
    echo "$waits"
    status=1
fi
[ $status -eq 0 ] && echo "ok  zero -> maya -> jaal"
exit $status
