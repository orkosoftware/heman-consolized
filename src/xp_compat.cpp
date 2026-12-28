// Windows XP lacks some system functions that our C++ library and the port use, and has an older C runtime (msvcrt.dll).
// This file supplies the missing ones. They are used on every version of Windows that the 32-bit program runs on, so a
// test on a new Windows covers them too. Linked in by CMake (HEMAN_XP) ahead of the system's own import libraries.
#ifdef HEMAN_XP
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <psapi.h>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cerrno>
#include <malloc.h>
#include <cwchar>
#include <cwctype>
#include <cctype>
#include <io.h>

// Each replacement is seen by the linker under the system's own name, both as a function and as an imported pointer.
#define WINFN(ret, name, bytes, args)                                                                   \
    extern "C" ret WINAPI xp_##name args asm("_" #name "@" #bytes);                                     \
    extern "C" __attribute__((used)) void* const xpimp_##name asm("__imp__" #name "@" #bytes) = (void*)&xp_##name; \
    extern "C" ret WINAPI xp_##name args
#define CFN(ret, name, args)                                                                            \
    extern "C" ret __cdecl xp_##name args asm("_" #name);                                               \
    extern "C" __attribute__((used)) void* const xpimp_##name asm("__imp__" #name) = (void*)&xp_##name; \
    extern "C" ret __cdecl xp_##name args

// ---------------------------------------------------------------- waiting: XP's own keyed events
namespace {
typedef LONG(NTAPI* KeyedFn)(HANDLE, void*, BOOLEAN, LARGE_INTEGER*);
struct Nt {
    HANDLE event = nullptr;
    KeyedFn wait = nullptr, release = nullptr;
    LONG(NTAPI* set_info)(HANDLE, void*, void*, ULONG, ULONG) = nullptr;
    LONG(NTAPI* query_info)(HANDLE, void*, void*, ULONG, ULONG) = nullptr;
    ULONG(NTAPI* dos_error)(LONG) = nullptr;
    LONG(NTAPI* query_thread)(HANDLE, ULONG, void*, ULONG, ULONG*) = nullptr;
};
volatile LONG g_nt_state;  // 0 none, 1 being made, 2 ready
Nt g_nt;
Nt& nt() {
    while (g_nt_state != 2) {
        if (InterlockedCompareExchange(&g_nt_state, 1, 0) == 0) {
            HMODULE m = GetModuleHandleW(L"ntdll.dll");
            auto get = [m](const char* n) { return (void*)GetProcAddress(m, n); };
            auto create = (LONG(NTAPI*)(HANDLE*, ACCESS_MASK, void*, ULONG))get("NtCreateKeyedEvent");
            g_nt.wait = (KeyedFn)get("NtWaitForKeyedEvent");
            g_nt.release = (KeyedFn)get("NtReleaseKeyedEvent");
            g_nt.set_info = (decltype(g_nt.set_info))get("NtSetInformationFile");
            g_nt.query_info = (decltype(g_nt.query_info))get("NtQueryInformationFile");
            g_nt.dos_error = (decltype(g_nt.dos_error))get("RtlNtStatusToDosError");
            g_nt.query_thread = (decltype(g_nt.query_thread))get("NtQueryInformationThread");
            if (!create || !g_nt.wait || !g_nt.release || create(&g_nt.event, GENERIC_READ | GENERIC_WRITE, nullptr, 0) < 0) {
                MessageBoxA(nullptr, "This Windows is too old: Windows XP or later is needed.", "He-Man", MB_ICONERROR);
                ExitProcess(1);
            }
            InterlockedExchange(&g_nt_state, 2);
        } else Sleep(1);
    }
    return g_nt;
}

// A slim lock in one word: bit 0 = held alone, bits 1-10 = shared holders, the rest = threads waiting.
constexpr LONG ALONE = 1, SHARED = 2, SHARED_MASK = 0x7FE, WAITER = 0x800;
inline LONG cas(volatile LONG* p, LONG want, LONG set) { return InterlockedCompareExchange(p, set, want); }
void lock(volatile LONG* p, bool shared) {
    for (int spin = 0;;) {
        LONG v = *p;
        if (!(v & ALONE) && (shared || !(v & SHARED_MASK))) {
            if (cas(p, v, v + (shared ? SHARED : ALONE)) == v) return;
        } else if (spin < 200) { spin++; YieldProcessor(); }
        else if (cas(p, v, v + WAITER) == v) { nt().wait(nt().event, (void*)p, FALSE, nullptr); spin = 0; }
    }
}
bool try_lock(volatile LONG* p) {
    for (;;) {
        LONG v = *p;
        if (v & (ALONE | SHARED_MASK)) return false;
        if (cas(p, v, v + ALONE) == v) return true;
    }
}
void unlock(volatile LONG* p, bool shared) {
    for (;;) {
        LONG v = *p, left = v - (shared ? SHARED : ALONE);
        LONG wake = left & SHARED_MASK ? 0 : (LONG)((ULONG)left / WAITER);
        if (cas(p, v, left - wake * WAITER) != v) continue;
        while (wake--) nt().release(nt().event, (void*)p, FALSE, nullptr);  // each meets one waiting thread
        return;
    }
}
}  // namespace

WINFN(void, AcquireSRWLockExclusive, 4, (PSRWLOCK l)) { lock((volatile LONG*)l, false); }
WINFN(void, AcquireSRWLockShared, 4, (PSRWLOCK l)) { lock((volatile LONG*)l, true); }
WINFN(void, ReleaseSRWLockExclusive, 4, (PSRWLOCK l)) { unlock((volatile LONG*)l, false); }
WINFN(void, ReleaseSRWLockShared, 4, (PSRWLOCK l)) { unlock((volatile LONG*)l, true); }
WINFN(BOOLEAN, TryAcquireSRWLockExclusive, 4, (PSRWLOCK l)) { return try_lock((volatile LONG*)l); }

// A condition variable is the number of threads waiting on it.
WINFN(BOOL, SleepConditionVariableSRW, 16, (PCONDITION_VARIABLE cv, PSRWLOCK l, DWORD ms, ULONG flags)) {
    volatile LONG* n = (volatile LONG*)cv;
    bool shared = flags & CONDITION_VARIABLE_LOCKMODE_SHARED;
    InterlockedIncrement(n);
    unlock((volatile LONG*)l, shared);
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)ms * 10000;
    LONG st = nt().wait(nt().event, (void*)n, FALSE, ms == INFINITE ? nullptr : &t);
    bool timeout = st == 0x102;
    if (timeout) {
        for (;;) {
            LONG v = *n;
            if (v <= 0) {  // a waker has already counted us out and is about to release: meet it
                nt().wait(nt().event, (void*)n, FALSE, nullptr);
                timeout = false;
                break;
            }
            if (cas(n, v, v - 1) == v) break;
        }
    }
    lock((volatile LONG*)l, shared);
    if (timeout) { SetLastError(ERROR_TIMEOUT); return FALSE; }
    return TRUE;
}
WINFN(void, WakeConditionVariable, 4, (PCONDITION_VARIABLE cv)) {
    volatile LONG* n = (volatile LONG*)cv;
    for (;;) {
        LONG v = *n;
        if (v <= 0) return;
        if (cas(n, v, v - 1) == v) { nt().release(nt().event, (void*)n, FALSE, nullptr); return; }
    }
}
WINFN(void, WakeAllConditionVariable, 4, (PCONDITION_VARIABLE cv)) {
    volatile LONG* n = (volatile LONG*)cv;
    for (LONG v = InterlockedExchange(n, 0); v > 0; v--) nt().release(nt().event, (void*)n, FALSE, nullptr);
}
WINFN(BOOL, InitOnceExecuteOnce, 16, (PINIT_ONCE once, PINIT_ONCE_FN fn, PVOID arg, LPVOID* ctx)) {
    volatile LONG* s = (volatile LONG*)once;
    while (*s != 2) {
        if (cas(s, 0, 1) == 0) {
            BOOL ok = fn(once, arg, ctx);
            InterlockedExchange(s, ok ? 2 : 0);
            if (!ok) return FALSE;
        } else Sleep(1);
    }
    return TRUE;
}

// ---------------------------------------------------------------- per-thread data with a clean-up function
static struct { DWORD slot; PFLS_CALLBACK_FUNCTION fn; } g_fls[64];
static volatile LONG g_fls_count;
WINFN(DWORD, FlsAlloc, 4, (PFLS_CALLBACK_FUNCTION fn)) {
    DWORD s = TlsAlloc();
    if (s == TLS_OUT_OF_INDEXES || !fn) return s;
    LONG i = InterlockedIncrement(&g_fls_count) - 1;
    if (i < 64) { g_fls[i].slot = s; g_fls[i].fn = fn; }
    return s;
}
WINFN(PVOID, FlsGetValue, 4, (DWORD s)) { return TlsGetValue(s); }
WINFN(BOOL, FlsSetValue, 8, (DWORD s, PVOID v)) { return TlsSetValue(s, v); }
static void NTAPI thread_end(PVOID, DWORD why, PVOID) {
    if (why != DLL_THREAD_DETACH) return;
    for (LONG i = 0; i < g_fls_count && i < 64; i++) {
        if (!g_fls[i].fn) continue;
        if (void* v = TlsGetValue(g_fls[i].slot)) { TlsSetValue(g_fls[i].slot, nullptr); g_fls[i].fn(v); }
    }
}
extern "C" __attribute__((section(".CRT$XLY"), used)) PIMAGE_TLS_CALLBACK xp_thread_end = thread_end;

// ---------------------------------------------------------------- system information
WINFN(DWORD, GetActiveProcessorCount, 4, (WORD)) { SYSTEM_INFO i; GetSystemInfo(&i); return i.dwNumberOfProcessors; }
WINFN(DWORD, GetThreadId, 4, (HANDLE h)) {
    struct { LONG status; void* teb; HANDLE pid, tid; ULONG_PTR mask; LONG prio, base; } b{};
    if (!nt().query_thread || nt().query_thread(h, 0, &b, sizeof b, nullptr) < 0) return 0;
    return (DWORD)(ULONG_PTR)b.tid;
}
WINFN(BOOL, K32EnumProcessModules, 16, (HANDLE p, HMODULE* m, DWORD n, LPDWORD need)) {
    static auto fn = (BOOL(WINAPI*)(HANDLE, HMODULE*, DWORD, LPDWORD))(void*)GetProcAddress(LoadLibraryW(L"psapi.dll"), "EnumProcessModules");
    return fn ? fn(p, m, n, need) : FALSE;
}
WINFN(int, GetLocaleInfoEx, 16, (LPCWSTR, LCTYPE t, LPWSTR out, int n)) { return GetLocaleInfoW(LOCALE_USER_DEFAULT, t, out, n); }

// ---------------------------------------------------------------- files
static BOOL nt_result(LONG st) {
    if (st >= 0) return TRUE;
    SetLastError(nt().dos_error ? nt().dos_error(st) : ERROR_INVALID_FUNCTION);
    return FALSE;
}
WINFN(BOOL, GetFileInformationByHandleEx, 16, (HANDLE h, FILE_INFO_BY_HANDLE_CLASS k, LPVOID out, DWORD size)) {
    BY_HANDLE_FILE_INFORMATION i;
    if (k == FileAttributeTagInfo) {
        struct { ULONG attr, tag; } t{};
        ULONG_PTR io[2];
        if (size < sizeof t) { SetLastError(ERROR_BAD_LENGTH); return FALSE; }
        if (!nt_result(nt().query_info(h, io, &t, sizeof t, 35))) return FALSE;
        memcpy(out, &t, sizeof t);
        return TRUE;
    }
    if (k != FileBasicInfo && k != FileStandardInfo) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!GetFileInformationByHandle(h, &i)) return FALSE;
    auto big = [](FILETIME f) { LARGE_INTEGER l; l.LowPart = f.dwLowDateTime; l.HighPart = (LONG)f.dwHighDateTime; return l; };
    if (k == FileBasicInfo) {
        if (size < sizeof(FILE_BASIC_INFO)) { SetLastError(ERROR_BAD_LENGTH); return FALSE; }
        auto* b = (FILE_BASIC_INFO*)out;
        b->CreationTime = big(i.ftCreationTime);
        b->LastAccessTime = big(i.ftLastAccessTime);
        b->LastWriteTime = b->ChangeTime = big(i.ftLastWriteTime);
        b->FileAttributes = i.dwFileAttributes;
    } else {
        if (size < sizeof(FILE_STANDARD_INFO)) { SetLastError(ERROR_BAD_LENGTH); return FALSE; }
        auto* s = (FILE_STANDARD_INFO*)out;
        s->EndOfFile.LowPart = i.nFileSizeLow;
        s->EndOfFile.HighPart = (LONG)i.nFileSizeHigh;
        s->AllocationSize = s->EndOfFile;
        s->NumberOfLinks = i.nNumberOfLinks;
        s->DeletePending = FALSE;
        s->Directory = (i.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    return TRUE;
}
WINFN(BOOL, SetFileInformationByHandle, 16, (HANDLE h, FILE_INFO_BY_HANDLE_CLASS k, LPVOID in, DWORD size)) {
    ULONG_PTR io[2];
    if (k == FileDispositionInfo) { BOOLEAN del = ((FILE_DISPOSITION_INFO*)in)->DeleteFile; return nt_result(nt().set_info(h, io, &del, 1, 13)); }
    if (k == FileBasicInfo && size >= 36) { char b[40]{}; memcpy(b, in, 36); return nt_result(nt().set_info(h, io, b, 40, 4)); }
    if (k == FileEndOfFileInfo) return nt_result(nt().set_info(h, io, in, 8, 20));
    if ((int)k == 21 && size >= 4) { BOOLEAN del = *(ULONG*)in & 1; return nt_result(nt().set_info(h, io, &del, 1, 13)); }  // the "Ex" form
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}
WINFN(DWORD, GetFinalPathNameByHandleW, 16, (HANDLE h, LPWSTR out, DWORD n, DWORD)) {
    static thread_local union { struct { ULONG bytes; WCHAR name[32768]; } i; char raw[4 + 65536]; } b;
    ULONG_PTR io[2];
    if (!nt_result(nt().query_info(h, io, &b, sizeof b, 9))) return 0;  // the path without its drive
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(h, &fi)) return 0;
    const DWORD len = b.i.bytes / 2;
    WCHAR head[8] = L"\\\\?\\A:";
    DWORD drives = GetLogicalDrives();
    for (int pass = 0; pass < 2; pass++)
        for (int d = 0; d < 26; d++) {
            if (!(drives >> d & 1)) continue;
            WCHAR root[4] = {(WCHAR)('A' + d), ':', '\\', 0};
            UINT type = GetDriveTypeW(root);
            if ((type == DRIVE_FIXED) != (pass == 0) || type == DRIVE_NO_ROOT_DIR) continue;
            DWORD serial = 0;
            if (!GetVolumeInformationW(root, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0) || serial != fi.dwVolumeSerialNumber) continue;
            head[4] = root[0];
            if (n < len + 7) return len + 7;
            memcpy(out, head, 12);
            memcpy(out + 6, b.i.name, len * 2);
            out[6 + len] = 0;
            return 6 + len;
        }
    SetLastError(ERROR_PATH_NOT_FOUND);
    return 0;
}
WINFN(BOOLEAN, CreateSymbolicLinkW, 12, (LPCWSTR, LPCWSTR, DWORD)) { SetLastError(ERROR_NOT_SUPPORTED); return FALSE; }

// ---------------------------------------------------------------- C runtime: start-up
extern "C" {
int __getmainargs(int*, char***, char***, int, int*);
int _XcptFilter(unsigned long, PEXCEPTION_POINTERS);
int __mingw_vsnprintf(char*, size_t, const char*, va_list);
int __mingw_vsnwprintf(wchar_t*, size_t, const wchar_t*, va_list);
int __mingw_vsscanf(const char*, const char*, va_list);
}
CFN(int, _configure_narrow_argv, (int)) {
    static int argc, mode;
    static char **argv, **env;
    return __getmainargs(&argc, &argv, &env, 0, &mode);
}
CFN(int, _initialize_narrow_environment, ()) { return 0; }
CFN(int, _seh_filter_exe, (unsigned long code, PEXCEPTION_POINTERS p)) { return _XcptFilter(code, p); }
CFN(int, _set_new_mode, (int)) { return 0; }
typedef void(__cdecl* InvalidFn)(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t);
CFN(InvalidFn, _set_invalid_parameter_handler, (InvalidFn)) { return nullptr; }

// ---------------------------------------------------------------- C runtime: printing and reading
CFN(unsigned, _get_output_format, ()) { return 1; }  // 1e+20, not 1e+020
CFN(int, __stdio_common_vsprintf, (unsigned long long opt, char* out, size_t n, const char* f, _locale_t, va_list a)) {
    int r = __mingw_vsnprintf(out, out ? n : 0, f, a);
    if (!(opt & 2) && out && n != (size_t)-1 && r >= (int)n) return -1;  // the older way of reporting a full buffer
    return r;
}
CFN(int, __stdio_common_vfprintf, (unsigned long long, FILE* to, const char* f, _locale_t, va_list a)) {
    char small[1024];
    va_list b;
    va_copy(b, a);
    int n = __mingw_vsnprintf(small, sizeof small, f, b);
    va_end(b);
    if (n < 0) return n;
    if (n < (int)sizeof small) return (int)fwrite(small, 1, (size_t)n, to);
    char* big = (char*)malloc((size_t)n + 1);
    if (!big) return -1;
    __mingw_vsnprintf(big, (size_t)n + 1, f, a);
    n = (int)fwrite(big, 1, (size_t)n, to);
    free(big);
    return n;
}
CFN(int, __stdio_common_vfwprintf, (unsigned long long, FILE* to, const wchar_t* f, _locale_t, va_list a)) {
    wchar_t w[2048];
    int n = __mingw_vsnwprintf(w, 2048, f, a);
    if (n < 0 || n >= 2048) return -1;
    for (int i = 0; i < n; i++) fputwc((wint_t)w[i], to);
    return n;
}
CFN(int, __stdio_common_vsscanf, (unsigned long long, const char* s, size_t, const char* f, _locale_t, va_list a)) { return __mingw_vsscanf(s, f, a); }

// The plain names too: XP's own versions know neither %lld nor %zu.
#define PRINTER(name, args, last, call)                                                                 \
    extern "C" int __cdecl xp_##name args asm("_" #name);                                               \
    extern "C" __attribute__((used)) void* const xpimp_##name asm("__imp__" #name) = (void*)&xp_##name; \
    extern "C" int __cdecl xp_##name args { va_list a; va_start(a, last); int r = call; va_end(a); return r; }
CFN(int, vsnprintf, (char* d, size_t n, const char* f, va_list a)) { return __mingw_vsnprintf(d, n, f, a); }
CFN(int, vsprintf, (char* d, const char* f, va_list a)) { return __mingw_vsnprintf(d, 0x7FFFFFFF, f, a); }
CFN(int, vfprintf, (FILE* to, const char* f, va_list a)) { return xp___stdio_common_vfprintf(0, to, f, nullptr, a); }
CFN(int, vfwprintf, (FILE* to, const wchar_t* f, va_list a)) { return xp___stdio_common_vfwprintf(0, to, f, nullptr, a); }
CFN(int, vsscanf, (const char* s, const char* f, va_list a)) { return __mingw_vsscanf(s, f, a); }
PRINTER(snprintf, (char* d, size_t n, const char* f, ...), f, __mingw_vsnprintf(d, n, f, a))
PRINTER(sprintf, (char* d, const char* f, ...), f, __mingw_vsnprintf(d, 0x7FFFFFFF, f, a))
PRINTER(fprintf, (FILE* to, const char* f, ...), f, xp___stdio_common_vfprintf(0, to, f, nullptr, a))
PRINTER(printf, (const char* f, ...), f, xp___stdio_common_vfprintf(0, stdout, f, nullptr, a))
PRINTER(fwprintf, (FILE* to, const wchar_t* f, ...), f, xp___stdio_common_vfwprintf(0, to, f, nullptr, a))
PRINTER(sscanf, (const char* s, const char* f, ...), f, __mingw_vsscanf(s, f, a))

// ---------------------------------------------------------------- C runtime: files over 2 GB, and names in UTF-8
CFN(int, _fseeki64, (FILE* f, long long off, int from)) {
    if (from == SEEK_CUR) {
        fpos_t at;
        if (fgetpos(f, &at)) return -1;
        off += (long long)at;
        from = SEEK_SET;
    } else if (from == SEEK_END) {
        fflush(f);
        long long size = _filelengthi64(_fileno(f));
        if (size < 0) return -1;
        off += size;
    }
    if (off < 0) { errno = EINVAL; return -1; }
    fpos_t to = (fpos_t)off;
    fflush(f);
    return fsetpos(f, &to);
}
CFN(long long, _ftelli64, (FILE* f)) { fpos_t at; return fgetpos(f, &at) ? -1 : (long long)at; }
CFN(FILE*, fopen, (const char* name, const char* mode)) {
    wchar_t n[1024], m[16];
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, n, 1024) || !MultiByteToWideChar(CP_UTF8, 0, mode, -1, m, 16)) { errno = EINVAL; return nullptr; }
    return _wfopen(n, m);
}
CFN(void, _lock_file, (FILE*)) {}
CFN(void, _unlock_file, (FILE*)) {}

// ---------------------------------------------------------------- C runtime: locales. Only the plain "C" one is used.
static char g_locale[64];
CFN(_locale_t, _create_locale, (int, const char* name)) {
    return name && (!strcmp(name, "C") || !strcmp(name, "POSIX") || !*name) ? (_locale_t)g_locale : nullptr;
}
CFN(void, _free_locale, (_locale_t)) {}
CFN(int, _configthreadlocale, (int)) { return 2; }
#define IS_L(name) CFN(int, _##name##_l, (wint_t ch, _locale_t)) { return name(ch); }
IS_L(iswalpha) IS_L(iswcntrl) IS_L(iswdigit) IS_L(iswlower) IS_L(iswprint) IS_L(iswpunct) IS_L(iswspace) IS_L(iswupper) IS_L(iswxdigit)
CFN(wint_t, _towlower_l, (wint_t ch, _locale_t)) { return towlower(ch); }
CFN(wint_t, _towupper_l, (wint_t ch, _locale_t)) { return towupper(ch); }
CFN(int, _tolower_l, (int ch, _locale_t)) { return tolower(ch); }
CFN(int, _toupper_l, (int ch, _locale_t)) { return toupper(ch); }
CFN(int, _strcoll_l, (const char* a, const char* b, _locale_t)) { return strcmp(a, b); }
CFN(int, _wcscoll_l, (const wchar_t* a, const wchar_t* b, _locale_t)) { return wcscmp(a, b); }
CFN(size_t, _strxfrm_l, (char* d, const char* s, size_t n, _locale_t)) { size_t l = strlen(s); if (n) { strncpy(d, s, n); } return l; }
CFN(size_t, _wcsxfrm_l, (wchar_t* d, const wchar_t* s, size_t n, _locale_t)) { size_t l = wcslen(s); if (n) { wcsncpy(d, s, n); } return l; }
CFN(int, _mbtowc_l, (wchar_t* d, const char* s, size_t n, _locale_t)) {
    if (!s) return 0;
    if (!n) return -1;
    if (d) *d = (unsigned char)*s;
    return *s != 0;
}
CFN(double, _strtod_l, (const char* s, char** e, _locale_t)) { return strtod(s, e); }
CFN(size_t, _strftime_l, (char* d, size_t n, const char* f, const struct tm* t, _locale_t)) { return strftime(d, n, f, t); }

// ---------------------------------------------------------------- C runtime: text and time
CFN(size_t, strnlen, (const char* s, size_t n)) { size_t i = 0; while (i < n && s[i]) i++; return i; }
CFN(size_t, wcsnlen, (const wchar_t* s, size_t n)) { size_t i = 0; while (i < n && s[i]) i++; return i; }
CFN(errno_t, wcrtomb_s, (size_t* got, char* d, size_t n, wchar_t w, mbstate_t*)) {
    if (d && !n) return ERANGE;
    if (d) *d = w < 256 ? (char)w : '?';
    if (got) *got = 1;
    return 0;
}
CFN(errno_t, strerror_s, (char* d, size_t n, int e)) {
    const char* s = strerror(e);
    if (!n) return ERANGE;
    strncpy(d, s ? s : "unknown error", n - 1);
    d[n - 1] = 0;
    return 0;
}
// XP's own functions hand out one shared result
static volatile LONG g_time_lock;
static errno_t copy_time(struct tm* (*fn)(const long long*), struct tm* d, const long long* t) {
    if (!d || !t) return EINVAL;
    lock(&g_time_lock, false);
    struct tm* r = fn(t);
    if (r) *d = *r;
    unlock(&g_time_lock, false);
    return r ? 0 : EINVAL;
}
CFN(errno_t, _gmtime64_s, (struct tm* d, const long long* t)) { return copy_time(_gmtime64, d, t); }
CFN(errno_t, _localtime64_s, (struct tm* d, const long long* t)) { return copy_time(_localtime64, d, t); }
extern "C" unsigned char WINAPI SystemFunction036(void*, ULONG);
CFN(errno_t, rand_s, (unsigned* v)) { return SystemFunction036(v, 4) ? 0 : EINVAL; }
#endif
