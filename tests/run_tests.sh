#!/bin/sh
# Runs the tests that `make test` built, inside build/tests/run: a fresh copy of
# game_files/models, scripts, prefabs, ui and project.ini, so tests can write files freely.
# Usage (from the project folder): sh tests/run_tests.sh model comp ... docs
# Each test's full output goes to build/tests/<name>.log; only failures are printed in full.

cd build/tests || exit 1
rm -rf run
mkdir -p run/game_files || exit 1
cp -r ../../game_files/models ../../game_files/scripts ../../game_files/prefabs ../../game_files/ui ../../game_files/project.ini run/game_files/ || exit 1
# The start menu pauses the game until it is closed: tests play without it
sed -i "/^start_menu/d" run/game_files/project.ini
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
        run lua_doc_test ../lua_doc_test.exe ../../../docs
        run doc_check ../doc_check.exe ../../../docs ../../../tests/docs/*.c ../../../tests/*.c \
            ../../../tests/*.h ../../../src/engine/engine.h ../../../Makefile
    else
        run "${t}_test" "../${t}_test.exe"
    fi
done

if [ -n "$failed" ]; then
    echo "FAILED:$failed (logs in build/tests)"
    exit 1
fi
echo "All $count tests passed."
