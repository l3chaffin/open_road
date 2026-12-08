#!/bin/sh
# Runs the tests that `make test` built, inside <test dir>/run: a fresh copy of
# game_files/models, scripts, prefabs, ui and project.ini, so tests can write files freely.
# Usage (from the project folder): sh tests/run_tests.sh build/tests <exe suffix> model comp ... docs
# (the suffix: .exe on Windows, "" elsewhere)
# Each test's full output goes to <test dir>/<name>.log; only failures are printed in full.

root=$(pwd)
dir=$1; exe=$2; shift 2
cd "$dir" || exit 1
rm -rf run
mkdir -p run/game_files || exit 1
cp -r "$root/game_files/models" "$root/game_files/scripts" "$root/game_files/prefabs" "$root/game_files/ui" \
    "$root/game_files/project.ini" run/game_files/ || exit 1
# The start menu pauses the game until it is closed: tests play without it
sed "/^start_menu/d" run/game_files/project.ini > run/project.ini && mv run/project.ini run/game_files/project.ini
cd run

failed=""
count=0
run() {
    name=$1; shift
    count=$((count + 1))
    if "$@" > "../$name.log" 2>&1; then
        tail -n 1 "../$name.log"
    else
        code=$?
        cat "../$name.log"
        echo "$name: FAILED (exit code $code)"
        failed="$failed $name"
    fi
}

for t in "$@"; do
    if [ "$t" = docs ]; then
        run lua_doc_test ../lua_doc_test$exe "$root/docs"
        run doc_check ../doc_check$exe "$root/docs" "$root"/tests/docs/*.c "$root"/tests/*.c \
            "$root"/tests/*.h "$root/src/engine/engine.h" "$root/Makefile"
    else
        run "${t}_test" "../${t}_test$exe"
    fi
done

if [ -n "$failed" ]; then
    echo "FAILED:$failed (logs in $dir)"
    exit 1
fi
echo "All $count tests passed."
