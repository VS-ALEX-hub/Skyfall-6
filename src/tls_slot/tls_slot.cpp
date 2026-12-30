// gdktls_N.dll — owns exactly one implicit-TLS index whose per-thread block is
// GDK_TLS_SLOT_BYTES large, and forwards thread attach/detach to the host.
//
// The block is allocated, initialized and freed by ntdll from this DLL's TLS
// template; the host only copies a guest module's TLS template into it. Built without any CRT so that no code in this
// DLL touches its own TLS (the guest owns the block's contents).

#include <windows.h>

#ifndef GDK_TLS_SLOT_BYTES
#define GDK_TLS_SLOT_BYTES 16384
#endif

typedef void(WINAPI* GdkTlsSlotCallback)(void* ctx, DWORD reason);

extern "C" {

// Same layout as the CRT's tlssup: markers in .tls / .tls$ZZZ bracket the
// compiler-emitted .tls$ contributions.
ULONG _tls_index = 0;

#pragma data_seg(".tls")
__declspec(allocate(".tls")) char _tls_start = 0;
#pragma data_seg(".tls$ZZZ")
__declspec(allocate(".tls$ZZZ")) char _tls_end = 0;
#pragma data_seg()

// The reserve must be real template bytes: ntdll sizes each thread's block as
// End - Start of the template and ignores SizeOfZeroFill (verified on 19045).
// A zero-initialized __declspec(thread) array still lands in the .tls$ template.
#if GDK_TLS_SLOT_BYTES > 0
__declspec(thread) __declspec(align(16)) unsigned char g_slot_reserve[GDK_TLS_SLOT_BYTES];
__declspec(dllexport) unsigned char WINAPI GdkTlsSlot_Touch(void) { return g_slot_reserve[0]; }  // keeps it referenced
#else
__declspec(thread) ULONG_PTR g_slot_marker = 0x67646B74;  // notifier: a non-empty template is enough
#endif

#pragma section(".rdata$T", long, read)
static const PIMAGE_TLS_CALLBACK g_no_callbacks[] = {nullptr};
__declspec(allocate(".rdata$T")) extern const IMAGE_TLS_DIRECTORY64 _tls_used = {
    reinterpret_cast<ULONGLONG>(&_tls_start), reinterpret_cast<ULONGLONG>(&_tls_end),
    reinterpret_cast<ULONGLONG>(&_tls_index), reinterpret_cast<ULONGLONG>(&g_no_callbacks[0]), 0,
    IMAGE_SCN_ALIGN_16BYTES};
#pragma comment(linker, "/INCLUDE:_tls_used")

static GdkTlsSlotCallback volatile g_callback = nullptr;
static void* volatile g_context = nullptr;

__declspec(dllexport) ULONG WINAPI GdkTlsSlot_GetIndex(void) { return _tls_index; }

// Bytes available in each thread's block for this slot.
__declspec(dllexport) SIZE_T WINAPI GdkTlsSlot_Capacity(void) { return SIZE_T(&_tls_end - &_tls_start); }

__declspec(dllexport) void WINAPI GdkTlsSlot_SetCallback(GdkTlsSlotCallback cb, void* ctx) {
  g_context = ctx;
  g_callback = cb;
}

// Load-bearing: the Windows 10/11 loader skips TLS index allocation for a
// dynamically loaded DLL with an empty import table (verified on 19045: every
// copy reported index 0 and aliased the host's block). This export keeps a
// kernel32 import alive.
__declspec(dllexport) DWORD WINAPI GdkTlsSlot_ThreadId(void) { return GetCurrentThreadId(); }

BOOL WINAPI GdkTlsSlotEntry(HINSTANCE, DWORD reason, LPVOID) {
  if (reason == DLL_THREAD_ATTACH || reason == DLL_THREAD_DETACH) {
    GdkTlsSlotCallback cb = g_callback;
    if (cb) cb(g_context, reason);
  }
  return TRUE;
}

}  // extern "C"
