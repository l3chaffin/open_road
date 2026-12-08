// The log: every TraceLog line goes to the console (as raylib prints it), to logs/<name>.log and to
// a ring of the newest lines that crash reports include (crash.c).
#include "internal.h"
#include "crash.h"
#include <time.h>

#define LOG_RING (32*1024)              // bytes of recent log text kept for crash reports

static char ring[LOG_RING];
static unsigned ringPos;                // where the next byte goes
static bool ringFull;                   // ringPos has wrapped at least once
static FILE *logFile;
static char logDir[DATA_PATH_MAX], logName[64] = "engine", logPath[DATA_PATH_MAX + 80];
static volatile int lockFlag;           // the audio thread logs too

static void Lock(void) { while (__sync_lock_test_and_set(&lockFlag, 1)) { } }
static void Unlock(void) { __sync_lock_release(&lockFlag); }

static void RingPut(const char *s)
{
    for (; *s; s++)
    {
        ring[ringPos++] = *s;
        if (ringPos == LOG_RING) { ringPos = 0; ringFull = true; }
    }
}

// No lock: the crash handler calls it, maybe while the crashed thread held the lock
int Log_Recent(char *out, int size)
{
    if (!out || size <= 0) return 0;
    unsigned pos = ringPos, avail = ringFull ? LOG_RING : pos;
    unsigned n = avail < (unsigned)(size - 1) ? avail : (unsigned)(size - 1);
    unsigned start = (pos + LOG_RING - n) % LOG_RING;
    int k = 0;
    if (n < avail || ringFull)          // the start may be in the middle of a line: begin at the next one
    {
        unsigned skip = 0;
        while (skip < n && ring[(start + skip) % LOG_RING] != '\n') skip++;
        if (skip < n) { start = (start + skip + 1) % LOG_RING; n -= skip + 1; }
    }
    for (unsigned i = 0; i < n; i++) out[k++] = ring[(start + i) % LOG_RING];
    out[k] = 0;
    return k;
}

const char *Log_Dir(void) { return logDir; }
const char *Log_Name(void) { return logName; }
const char *Log_FilePath(void) { return logFile ? logPath : ""; }
void Log_FlushFile(void) { if (logFile) fflush(logFile); }

static void OnLog(int level, const char *text, va_list args)
{
    static const char *tags[] = { "", "TRACE", "DEBUG", "INFO", "WARNING", "ERROR", "FATAL" };
    const char *tag = (level >= 0 && level < (int)(sizeof(tags)/sizeof(tags[0]))) ? tags[level] : "LOG";
    char msg[2048];
    vsnprintf(msg, sizeof(msg), text, args);
    printf("%s: %s\n", tag, msg);       // the console, as raylib prints it without a callback
    time_t now = time(NULL);
    char line[2200];
    Lock();
    struct tm *tm = localtime(&now);
    snprintf(line, sizeof(line), "%02d:%02d:%02d %s: %s\n", tm ? tm->tm_hour : 0, tm ? tm->tm_min : 0, tm ? tm->tm_sec : 0, tag, msg);
    RingPut(line);
    if (logFile)
    {
        fputs(line, logFile);
        if (level >= LOG_WARNING) fflush(logFile);      // warnings and errors reach the disk even if the process dies next
    }
    Unlock();
    if (level == LOG_FATAL)             // raylib leaves the exit to the callback
    {
        fflush(stdout);
        Crash_ReportFatal(msg);
        Log_FlushFile();
        exit(EXIT_FAILURE);
    }
}

void Log_Start(const char *name)
{
    snprintf(logName, sizeof(logName), "%s", name && name[0] ? name : "engine");
    snprintf(logDir, sizeof(logDir), "%slogs", GetApplicationDirectory());
    SetTraceLogCallback(OnLog);
    if (!DirectoryExists(logDir)) MakeDirectory(logDir);
    char prev[sizeof(logPath)];
    snprintf(logPath, sizeof(logPath), "%s/%s.log", logDir, logName);
    snprintf(prev, sizeof(prev), "%s/%s.prev.log", logDir, logName);
    if (logFile) { fclose(logFile); logFile = NULL; }
    if (FileExists(logPath)) { remove(prev); rename(logPath, prev); }
    logFile = fopen(logPath, "w");
    if (!logFile) { TraceLog(LOG_WARNING, "LOG: cannot write %s", logPath); return; }
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char when[64] = "";
    if (tm) strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", tm);
    fprintf(logFile, "open-road %s log, started %s\n", logName, when);
    fflush(logFile);
}
