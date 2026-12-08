// Crash reports: on a crash (any thread), an abort or a LOG_FATAL message, a text report in the
// logs folder with the reason, the stack (module+offset, and a symbol name when dbghelp finds one)
// and the newest log lines, plus a minidump of the process for a debugger (Visual Studio, WinDbg).
// It does not include raylib: the OS headers clash with raylib's names (crash.h is the link to log.c).
//
// A stack line reads "player.exe+0x1a2b3 (linked 0x14001a2b3)"; with a build made with -g,
//   addr2line -f -e player.exe 0x14001a2b3
// prints the function and source line.
#include "crash.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

void Crash_Install(bool showDialog);
const char *Crash_LastReport(void);

static bool installed, dialog;
static char lastReport[1024];
const char *Crash_LastReport(void) { return lastReport; }

// The report is built in static memory: the heap may be what broke
static char text[96*1024];
static int textLen;

static void Add(const char *fmt, ...)
{
    if (textLen >= (int)sizeof(text) - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(text + textLen, sizeof(text) - textLen, fmt, ap);
    va_end(ap);
    if (n > 0) textLen += n;
    if (textLen > (int)sizeof(text) - 1) textLen = (int)sizeof(text) - 1;
}

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>

static volatile LONG crashing;
static bool symbolsReady;
static HMODULE exeModule;
static ULONGLONG exeLinkBase;           // the base the executable was linked for (the loader moves it; addr2line wants this one)

// The executable's link base, from its file: the header in memory holds where it was loaded instead
static ULONGLONG ReadLinkBase(HMODULE mod)
{
    char path[MAX_PATH];
    if (!GetModuleFileNameA(mod, path, sizeof(path))) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    ULONGLONG base = 0;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS nt;
    if (fread(&dos, sizeof(dos), 1, f) == 1 && dos.e_magic == IMAGE_DOS_SIGNATURE && fseek(f, dos.e_lfanew, SEEK_SET) == 0 &&
        fread(&nt, sizeof(nt), 1, f) == 1 && nt.Signature == IMAGE_NT_SIGNATURE)
        base = nt.OptionalHeader.ImageBase;
    fclose(f);
    return base;
}

static const char *ExceptionName(DWORD code)
{
    switch (code)
    {
        case EXCEPTION_ACCESS_VIOLATION: return "Access violation";
        case EXCEPTION_STACK_OVERFLOW: return "Stack overflow";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "Integer division by zero";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "Illegal instruction";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "Array bounds exceeded";
        case EXCEPTION_DATATYPE_MISALIGNMENT: return "Misaligned data";
        case EXCEPTION_IN_PAGE_ERROR: return "In-page error (a file or device read failed)";
        case EXCEPTION_PRIV_INSTRUCTION: return "Privileged instruction";
        case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "Float division by zero";
        case EXCEPTION_BREAKPOINT: return "Breakpoint";
        default: return "Exception";
    }
}

// "player.exe+0x1a2b3 (linked 0x14001a2b3) Name+0x10" for an address
static void AddAddress(DWORD64 addr)
{
    HMODULE mod = NULL;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(ULONG_PTR)addr, &mod) && mod)
        GetModuleFileNameA(mod, path, sizeof(path));
    const char *file = strrchr(path, '\\');
    file = file ? file + 1 : path;
    if (!mod) { Add("0x%016llx", (unsigned long long)addr); return; }
    DWORD64 off = addr - (DWORD64)(ULONG_PTR)mod;
    Add("%s+0x%llx", file, (unsigned long long)off);
    if (mod == exeModule && exeLinkBase) Add(" (linked 0x%llx)", (unsigned long long)(exeLinkBase + off));
    if (symbolsReady)
    {
        union { SYMBOL_INFO info; char buf[sizeof(SYMBOL_INFO) + 256]; } sym;
        memset(&sym, 0, sizeof(sym));
        sym.info.SizeOfStruct = sizeof(SYMBOL_INFO);
        sym.info.MaxNameLen = 255;
        DWORD64 disp = 0;
        if (SymFromAddr(GetCurrentProcess(), addr, &disp, &sym.info)) Add(" %s+0x%llx", sym.info.Name, (unsigned long long)disp);
    }
}

static void AddStack(const CONTEXT *ctx)
{
    CONTEXT c = *ctx;
    STACKFRAME64 f;
    memset(&f, 0, sizeof(f));
#if defined(_M_X64) || defined(__x86_64__)
    DWORD machine = IMAGE_FILE_MACHINE_AMD64;
    f.AddrPC.Offset = c.Rip; f.AddrStack.Offset = c.Rsp; f.AddrFrame.Offset = c.Rbp;
#else
    DWORD machine = IMAGE_FILE_MACHINE_I386;
    f.AddrPC.Offset = c.Eip; f.AddrStack.Offset = c.Esp; f.AddrFrame.Offset = c.Ebp;
#endif
    f.AddrPC.Mode = f.AddrStack.Mode = f.AddrFrame.Mode = AddrModeFlat;
    Add("Stack:\n");
    for (int i = 0; i < 64; i++)
    {
        if (!StackWalk64(machine, GetCurrentProcess(), GetCurrentThread(), &f, &c, NULL, SymFunctionTableAccess64, SymGetModuleBase64, NULL)) break;
        if (!f.AddrPC.Offset) break;
        Add("  #%02d  ", i);
        AddAddress(f.AddrPC.Offset);
        Add("\n");
    }
}

static HANDLE CreateNew(const char *path) { return CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL); }

// logs/crash-<name>-<date>-<time>[-n] + ext: the first name not taken
static HANDLE OpenReport(char *base, int size, const char *ext)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    char path[MAX_PATH + 80];
    for (int n = 1; n < 100; n++)
    {
        snprintf(base, size, "%s/crash-%s-%04d%02d%02d-%02d%02d%02d%s", Log_Dir(), Log_Name(), t.wYear, t.wMonth, t.wDay,
                 t.wHour, t.wMinute, t.wSecond, n > 1 ? "-" : "");
        if (n > 1) snprintf(base + strlen(base), size - strlen(base), "%d", n);
        snprintf(path, sizeof(path), "%s%s", base, ext);
        HANDLE h = CreateNew(path);
        if (h != INVALID_HANDLE_VALUE) return h;
        if (GetLastError() != ERROR_FILE_EXISTS) return INVALID_HANDLE_VALUE;
    }
    return INVALID_HANDLE_VALUE;
}

// ctx: the stack to list (NULL: none). ep: the exception, for the minidump (NULL with dump: no exception record)
static void WriteReport(const char *reason, const CONTEXT *ctx, EXCEPTION_POINTERS *ep, bool dump)
{
    char base[MAX_PATH + 64];
    HANDLE h = OpenReport(base, sizeof(base), ".txt");
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    textLen = 0;
    Add("open-road crash report\r\nProgram: %s\r\nTime: %04d-%02d-%02d %02d:%02d:%02d\r\nReason: %s\r\n", Log_Name(),
        t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, reason);
    if (ctx) AddStack(ctx);
    bool dumped = false;
    if (dump)
    {
        char dmp[MAX_PATH + 80];
        snprintf(dmp, sizeof(dmp), "%s.dmp", base);
        HANDLE d = CreateNew(dmp);
        if (d != INVALID_HANDLE_VALUE)
        {
            MINIDUMP_EXCEPTION_INFORMATION mei = { GetCurrentThreadId(), ep, FALSE };
            dumped = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), d,
                                       (MINIDUMP_TYPE)(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo),
                                       ep ? &mei : NULL, NULL, NULL);
            CloseHandle(d);
            if (!dumped) DeleteFileA(dmp);
        }
        const char *name = strrchr(base, '/');
        Add(dumped ? "Minidump: %s.dmp (open it in Visual Studio or WinDbg next to the .exe)\r\n" : "Minidump: could not be written\r\n", name ? name + 1 : base);
    }
    Add("\r\nLast log lines:\r\n");
    if (textLen < (int)sizeof(text) - 1) textLen += Log_Recent(text + textLen, (int)sizeof(text) - textLen);
    DWORD wrote = 0;
    WriteFile(h, text, (DWORD)textLen, &wrote, NULL);
    CloseHandle(h);
    snprintf(lastReport, sizeof(lastReport), "%s.txt", base);
    Log_FlushFile();
    if (dialog)
    {
        char msg[sizeof(lastReport) + 256];
        snprintf(msg, sizeof(msg), "%s stopped because of an error:\n%s\n\nA crash report was saved to:\n%s", Log_Name(), reason, lastReport);
        MessageBoxA(NULL, msg, "Crash", MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
    }
}

static LONG WINAPI OnException(EXCEPTION_POINTERS *ep)
{
    if (InterlockedExchange(&crashing, 1)) return EXCEPTION_EXECUTE_HANDLER;   // crashed again while reporting
    const EXCEPTION_RECORD *r = ep->ExceptionRecord;
    char reason[512];
    int n = snprintf(reason, sizeof(reason), "%s (0x%08lX)", ExceptionName(r->ExceptionCode), (unsigned long)r->ExceptionCode);
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 && n > 0 && n < (int)sizeof(reason))
    {
        ULONG_PTR op = r->ExceptionInformation[0];
        n += snprintf(reason + n, sizeof(reason) - n, " %s address 0x%llx", op == 0 ? "reading" : op == 1 ? "writing" : "executing",
                      (unsigned long long)r->ExceptionInformation[1]);
    }
    textLen = 0;
    AddAddress((DWORD64)(ULONG_PTR)r->ExceptionAddress);       // where, into the reason line
    if (n > 0 && n < (int)sizeof(reason)) snprintf(reason + n, sizeof(reason) - n, " at %.300s", text);
    WriteReport(reason, ep->ContextRecord, ep, true);
    return EXCEPTION_EXECUTE_HANDLER;       // ends the process (no Windows error dialog)
}

static void OnAbort(int sig)
{
    (void)sig;
    if (InterlockedExchange(&crashing, 1)) _exit(3);
    CONTEXT c;
    RtlCaptureContext(&c);
    WriteReport("abort() was called (a failed assert, or a Lua panic)", &c, NULL, true);
    _exit(3);
}

void Crash_ReportFatal(const char *reason)
{
    if (!installed || InterlockedExchange(&crashing, 1)) return;
    CONTEXT c;
    RtlCaptureContext(&c);
    char why[600];
    snprintf(why, sizeof(why), "fatal error: %s", reason);
    WriteReport(why, &c, NULL, false);
    InterlockedExchange(&crashing, 0);
}

void Crash_Install(bool showDialog)
{
    dialog = showDialog;
    if (installed) return;
    installed = true;
    exeModule = GetModuleHandleA(NULL);
    exeLinkBase = ReadLinkBase(exeModule);
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS);
    symbolsReady = SymInitialize(GetCurrentProcess(), NULL, TRUE);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetUnhandledExceptionFilter(OnException);
    ULONG guarantee = 64*1024;              // room on the stack to report a stack overflow
    SetThreadStackGuarantee(&guarantee);
    signal(SIGABRT, OnAbort);
}

#else   // other systems: a text report from a signal handler (no stack or minidump yet)

static volatile sig_atomic_t crashing;

static void WriteReport(const char *reason)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/crash-%s.txt", Log_Dir(), Log_Name());
    FILE *f = fopen(path, "w");
    if (!f) return;
    textLen = 0;
    Add("open-road crash report\nProgram: %s\nReason: %s\n\nLast log lines:\n", Log_Name(), reason);
    textLen += Log_Recent(text + textLen, (int)sizeof(text) - textLen);
    fwrite(text, 1, textLen, f);
    fclose(f);
    snprintf(lastReport, sizeof(lastReport), "%s", path);
    fprintf(stderr, "%s: %s\nA crash report was saved to %s\n", Log_Name(), reason, path);
}

static void OnSignal(int sig)
{
    if (crashing) _exit(3);
    crashing = 1;
    WriteReport(sig == SIGSEGV ? "segmentation fault" : sig == SIGABRT ? "abort() was called" : sig == SIGFPE ? "arithmetic error" : "illegal instruction");
    _exit(3);
}

void Crash_ReportFatal(const char *reason) { if (installed) { char why[600]; snprintf(why, sizeof(why), "fatal error: %s", reason); WriteReport(why); } }

void Crash_Install(bool showDialog)
{
    dialog = showDialog;
    if (installed) return;
    installed = true;
    signal(SIGSEGV, OnSignal); signal(SIGABRT, OnSignal); signal(SIGFPE, OnSignal); signal(SIGILL, OnSignal);
}
#endif
