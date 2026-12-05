// Shared helpers for the tests in tests/ (run them with `make test`).
//
// Each test is a small program that opens a hidden window, checks things with CHECK and
// returns non-zero if any check failed. `make test` runs every test inside build/tests/run,
// which holds a fresh copy of game_files/models, scripts, prefabs and project.ini, so a test may write,
// change or delete files in the data folder (Data_Dir) without touching the real project files.
#ifndef TEST_H
#define TEST_H

#include "engine.h"
#include <stdarg.h>
#include <stdio.h>

static int testFails = 0;

// CHECK(condition) or CHECK(condition, "printf format", args...): reports the line and the
// condition when it is false and counts the failure; the test keeps going.
#define CHECK(...) Test_Check(__LINE__, #__VA_ARGS__, __VA_ARGS__, "")

static void Test_Check(int line, const char *text, int ok, const char *fmt, ...)
{
    if (ok) return;
    testFails++;
    printf("FAIL line %d: %s", line, text);
    if (fmt[0])
    {
        printf("\n    ");
        va_list ap;
        va_start(ap, fmt);
        vprintf(fmt, ap);
        va_end(ap);
    }
    printf("\n");
}

// Opens a hidden window and the renderer (the engine needs a GL context even without drawing).
static void Test_Open(const char *name)
{
    setvbuf(stdout, NULL, _IONBF, 0);       // keep the output in order if the test crashes
    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_HIDDEN);
    InitWindow(320, 240, name);
    Render_Init();
    Project_Load(DEFAULT_PROJECT_DIR);      // the copy of game_files: its input actions are used by the sample scripts
}

// Prints the result line, closes the window and returns the exit code for main.
static int Test_Close(const char *name)
{
    printf("%s: %s (%d failed checks)\n", name, testFails ? "FAILED" : "passed", testFails);
    Render_Shutdown();
    CloseWindow();
    return testFails ? 1 : 0;
}

#endif
