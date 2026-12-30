// Deliberately does not include <windows.h>: these declarations bind to the
// kernelx_test.lib import library rather than kernel32.lib.

extern "C" __declspec(dllimport) unsigned long long __stdcall GetTickCount64();
extern "C" __declspec(dllimport) unsigned long long __stdcall XGdkCompatProbeUnimplemented();

unsigned long long kx_tick() { return GetTickCount64(); }
unsigned long long kx_probe() { return XGdkCompatProbeUnimplemented(); }
