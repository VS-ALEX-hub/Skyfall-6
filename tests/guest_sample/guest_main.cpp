// Loader self-test "title". Exit code = number of failed checks.

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>

extern "C" IMAGE_DOS_HEADER __ImageBase;
unsigned long long kx_tick();
unsigned long long kx_probe();

namespace {

int g_failures = 0;
void check(bool ok, const char* what) {
  std::printf("  [%s] %s\n", ok ? " ok " : "FAIL", what);
  if (!ok) ++g_failures;
}

// Absolute pointer in .data -> needs a DIR64 base relocation.
int g_reloc_target = 5;
int* volatile g_reloc_ptr = &g_reloc_target;

// Static TLS with an initialized template, and one with a dynamic initializer
// (MSVC runs those through a TLS callback / on-demand TLS init).
thread_local int tls_counter = 42;
struct Dynamic {
  Dynamic() : value(int(std::strlen("seven!!"))) {}
  int value;
};
thread_local Dynamic tls_dynamic;

bool seh_null_write_is_caught() {
  __try {
    *static_cast<volatile int*>(nullptr) = 1;
    return false;
  } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
    return true;
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::printf("guest_sample: running at %p (argc=%d, argv[0]=%s)\n", static_cast<void*>(&__ImageBase), argc,
              argc > 0 ? argv[0] : "?");

  check(GetModuleHandleW(nullptr) == reinterpret_cast<HMODULE>(&__ImageBase), "GetModuleHandleW(NULL) is the guest image");
  HMODULE from_addr = nullptr;
  check(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&check), &from_addr) &&
            from_addr == reinterpret_cast<HMODULE>(&__ImageBase),
        "GetModuleHandleExW(FROM_ADDRESS) finds the guest image");
  check(*g_reloc_ptr == 5, "base relocations applied");

  check(tls_counter == 42, "static TLS template on main thread");
  check(tls_dynamic.value == 7, "dynamic thread_local initializer on main thread");
  std::atomic<int> seen_counter{0}, seen_dynamic{0};
  std::thread worker([&] {
    seen_counter = tls_counter;
    seen_dynamic = tls_dynamic.value;
    tls_counter = 1000;
  });
  worker.join();
  check(seen_counter == 42 && seen_dynamic == 7, "TLS initialized on a new thread");
  check(tls_counter == 42, "TLS writes are per-thread");
  {
    // What console-built exes do (G6.exe: ~16,300 sites): skip _tls_index and read slot 0.
    // Only true when this exe owns OS TLS index 0, i.e. when run through gdkhost.exe.
    auto** tls_array = reinterpret_cast<unsigned char**>(__readgsqword(0x58));
    const auto* var = reinterpret_cast<const unsigned char*>(&tls_counter);
    const bool in_block0 = tls_array && tls_array[0] && var >= tls_array[0] && var < tls_array[0] + 4096;
    check(in_block0, "thread_local lives in OS TLS slot 0 (gs:[0x58][0], as console exes assume)");
  }

  bool caught = false;
  try {
    throw std::runtime_error("boom");
  } catch (const std::runtime_error& e) {
    caught = std::strcmp(e.what(), "boom") == 0;
  }
  check(caught, "C++ throw/catch (unwind tables + RtlPcToFileHeader)");
  check(seh_null_write_is_caught(), "SEH __try/__except on an access violation");

  check(kx_tick() > 0, "kernelx!GetTickCount64 bound through the shim's host fallback");
  check(kx_probe() == 0, "unimplemented kernelx!XGdkCompatProbeUnimplemented hits the logging stub");

  wchar_t path[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  check(std::wcsstr(path, L"guest_sample") != nullptr, "GetModuleFileNameW(NULL) reports the guest path");

  auto kx = GetModuleHandleW(L"kernelx.dll");
  check(kx != nullptr && GetProcAddress(kx, "GetTickCount64") != nullptr, "GetProcAddress on the kernelx shim handle");
  check(GetProcAddress(kx, "XGdkCompatDefinitelyMissing") == nullptr, "GetProcAddress reports missing shim exports as NULL");

  std::printf("guest_sample: %d failure(s)\n", g_failures);
  return g_failures;
}
