// Between log.c (which includes raylib) and crash.c (which includes the OS headers, which clash
// with raylib's names): plain C only.
#ifndef CRASH_H
#define CRASH_H

const char *Log_Dir(void);              // the logs folder (absolute), "" before Log_Start
const char *Log_Name(void);             // Log_Start's name
int Log_Recent(char *out, int size);    // safe to call from the crash handler: no allocation, no lock
void Log_FlushFile(void);
// A report now, from a LOG_FATAL message: the reason, this thread's stack and the last log lines
// (no minidump). Does nothing unless Crash_Install was called.
void Crash_ReportFatal(const char *reason);

#endif
