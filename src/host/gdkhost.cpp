// gdkhost.exe: the process image for a running title (Subsystem 1, TLS index 0).
//
// Compiled title executables address their thread-local data as gs:[0x58][0] directly (the
// MSVC executable convention: index 0 is always the process exe's), about 16,300 sites in
// G6.exe. So the title's exe must own index 0, and index 0 belongs to whatever image the OS
// started. This exe is that image: CRT-free, with nothing in its TLS directory but a
// GDK_HOST_TLS_BYTES reserve. It loads the real loader (gdkrun.dll, beside it) and hands
// over; the loader copies the guest exe's TLS template into this reserve on every thread and
// points the guest's _tls_index at 0. No title code is patched.
//
// Same TLS-directory construction as src/tls_slot/tls_slot.cpp (see the notes there: the
// reserve must be real template bytes; ntdll ignores SizeOfZeroFill).

#include <windows.h>

#ifndef GDK_HOST_TLS_BYTES
#define GDK_HOST_TLS_BYTES 65536
#endif

extern "C" {

ULONG _tls_index = 0;

#pragma data_seg(".tls")
__declspec(allocate(".tls")) char _tls_start = 0;
#pragma data_seg(".tls$ZZZ")
__declspec(allocate(".tls$ZZZ")) char _tls_end = 0;
#pragma data_seg()

__declspec(thread) __declspec(align(16)) unsigned char g_exe_tls_reserve[GDK_HOST_TLS_BYTES];

#pragma section(".rdata$T", long, read)
static const PIMAGE_TLS_CALLBACK g_no_callbacks[] = {nullptr};
__declspec(allocate(".rdata$T")) extern const IMAGE_TLS_DIRECTORY64 _tls_used = {
    reinterpret_cast<ULONGLONG>(&_tls_start), reinterpret_cast<ULONGLONG>(&_tls_end),
    reinterpret_cast<ULONGLONG>(&_tls_index), reinterpret_cast<ULONGLONG>(&g_no_callbacks[0]), 0,
    IMAGE_SCN_ALIGN_16BYTES};
#pragma comment(linker, "/INCLUDE:_tls_used")

// Queried by the loader through GetProcAddress(GetModuleHandle(nullptr), ...).
__declspec(dllexport) ULONG WINAPI GdkHost_TlsIndex(void) { return _tls_index; }
__declspec(dllexport) SIZE_T WINAPI GdkHost_TlsCapacity(void) { return SIZE_T(&_tls_end - &_tls_start); }
__declspec(dllexport) unsigned char WINAPI GdkHost_TlsTouch(void) { return g_exe_tls_reserve[0]; }  // keeps it referenced

typedef int(WINAPI* ChildMainFn)(void);

static wchar_t path[2048];  // static: a large stack array would need the CRT's __chkstk

void WINAPI GdkHostEntry(void) {
  DWORD n = GetModuleFileNameW(nullptr, path, 2048 - 16);
  if (n == 0 || n >= 2048 - 16) ExitProcess(1);
  DWORD cut = 0;
  for (DWORD i = 0; i < n; ++i)
    if (path[i] == L'\\' || path[i] == L'/') cut = i + 1;
  const wchar_t dll[] = L"gdkrun.dll";
  for (DWORD i = 0; i < sizeof dll / sizeof dll[0]; ++i) path[cut + i] = dll[i];
  HMODULE h = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!h) ExitProcess(0xC0000135);  // STATUS_DLL_NOT_FOUND
  auto main = reinterpret_cast<ChildMainFn>(GetProcAddress(h, "GdkRun_ChildMain"));
  ExitProcess(main ? UINT(main()) : 1);
}

}  // extern "C"
