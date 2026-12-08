// Log file and crash report test: runs itself as a child process that logs a line and then crashes
// (a write to a bad address), aborts, or logs LOG_FATAL, and checks the reports it leaves in logs/ next to
// the executable: the reason, a stack, the last log lines, a minidump for a crash (Windows); the log file
// and its .prev copy from the run before; and Log_Recent keeping whole lines.
#include "test.h"
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define CHILD "crashchild"

static int Child(const char *mode)
{
    Log_Start(CHILD);
    Crash_Install(false);           // no message box: nobody is there to close it
    TraceLog(LOG_WARNING, "about to %s", mode);
    if (strcmp(mode, "crash") == 0)     // a bad address, not NULL: sanitizer builds catch NULL first
    {
        volatile uintptr_t bad = 16;    // volatile: the compiler cannot see the address and warn
        *(volatile int *)bad = 1;
    }
    else if (strcmp(mode, "abort") == 0) abort();
    else if (strcmp(mode, "fatal") == 0) TraceLog(LOG_FATAL, "something is badly wrong");
    return 0;
}

// Deletes the child's reports, so each run's report is the only one
static void ClearReports(const char *dir)
{
    if (!DirectoryExists(dir)) return;
    FilePathList l = LoadDirectoryFiles(dir);
    for (unsigned i = 0; i < l.count; i++)
        if (strstr(GetFileName(l.paths[i]), "crash-" CHILD "-")) remove(l.paths[i]);
    UnloadDirectoryFiles(l);
}

// The report with this extension, read whole (NULL if none); the path goes to path
static char *FindReport(const char *dir, const char *ext, char *path, int size)
{
    path[0] = 0;
    FilePathList l = LoadDirectoryFiles(dir);
    for (unsigned i = 0; i < l.count; i++)
        if (strstr(GetFileName(l.paths[i]), "crash-" CHILD "-") && IsFileExtension(l.paths[i], ext)) snprintf(path, size, "%s", l.paths[i]);
    UnloadDirectoryFiles(l);
    return path[0] ? LoadFileText(path) : NULL;
}

static int RunChild(const char *mode)
{
    char cmd[1200];
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd), "\"\"%scrash_test.exe\" %s > NUL 2>&1\"", GetApplicationDirectory(), mode);
#else
    snprintf(cmd, sizeof(cmd), "'%scrash_test' %s > /dev/null 2>&1", GetApplicationDirectory(), mode);
#endif
    return system(cmd);
}

// What the reports name: the module in a stack line, a crash's reason. Only Windows writes minidumps.
#ifdef _WIN32
#define STACK_MODULE "crash_test.exe+0x"
#define CRASH_REASON "Access violation (0xC0000005) writing address 0x10"
#define DUMPS true
#else
#define STACK_MODULE "crash_test+0x"
#define CRASH_REASON "at address 0x10"
#define DUMPS false
#endif

static void TestMode(const char *dir, const char *mode, const char *reason, bool dump)
{
    ClearReports(dir);
    int code = RunChild(mode);
    CHECK(code != 0, "%s: the child failed (exit code %d)", mode, code);
    char path[1024];
    char *t = FindReport(dir, ".txt", path, sizeof(path));
    CHECK(t != NULL, "%s: a report was written", mode);
    if (t)
    {
        char about[64];
        snprintf(about, sizeof(about), "about to %s", mode);
        CHECK(strstr(t, reason) != NULL, "%s: the reason (%s) is in the report:\n%.400s", mode, reason, t);
        CHECK(strstr(t, "Stack:") && strstr(t, STACK_MODULE), "%s: the stack names the module:\n%.800s", mode, t);
        CHECK(strstr(t, about) != NULL, "%s: the last log lines are in it", mode);
        UnloadFileText(t);
    }
    char dmp[1024];
    FindReport(dir, ".dmp", dmp, sizeof(dmp));
    if (dump) CHECK(dmp[0] && GetFileLength(dmp) > 1000, "%s: a minidump was written (%s)", mode, dmp);
    else CHECK(!dmp[0], "%s: no minidump", mode);
}

static void TestRecent(void)
{
    char buf[64];
    TraceLog(LOG_WARNING, "first line");
    TraceLog(LOG_WARNING, "the newest line");
    int n = Log_Recent(buf, sizeof(buf));
    CHECK(n > 0 && n < (int)sizeof(buf) && strstr(buf, "the newest line\n"), "the newest line is kept: %s", buf);
    CHECK(buf[0] != 0 && strchr(buf, ':') && buf[2] == ':', "whole lines (starting with the time): %s", buf);
    CHECK(Log_Recent(buf, 1) == 0 && buf[0] == 0, "an empty buffer");
}

int main(int argc, char **argv)
{
    (void)Test_Open; (void)Test_Close;      // no window: the children must not need one
    if (argc > 1) return Child(argv[1]);
    setvbuf(stdout, NULL, _IONBF, 0);
    SetTraceLogLevel(LOG_WARNING);
    char dir[1024];
    snprintf(dir, sizeof(dir), "%slogs", GetApplicationDirectory());

    TestMode(dir, "crash", CRASH_REASON, DUMPS);
    TestMode(dir, "abort", "abort() was called", DUMPS);
    TestMode(dir, "fatal", "fatal error: something is badly wrong", false);
    ClearReports(dir);

    char *log = LoadFileText(TextFormat("%s/" CHILD ".log", dir));
    CHECK(log && strstr(log, "about to fatal") && strstr(log, "FATAL: something is badly wrong"), "the log file has the run's lines");
    if (log) UnloadFileText(log);
    char *prev = LoadFileText(TextFormat("%s/" CHILD ".prev.log", dir));
    CHECK(prev && strstr(prev, "about to abort"), "the run before is kept as .prev.log");
    if (prev) UnloadFileText(prev);

    Log_Start("crash_test");
    TestRecent();
    CHECK(strstr(Log_FilePath(), "crash_test.log") != NULL, "Log_FilePath: %s", Log_FilePath());

    printf("crash_test: %s (%d failed checks)\n", testFails ? "FAILED" : "passed", testFails);
    return testFails ? 1 : 0;
}
