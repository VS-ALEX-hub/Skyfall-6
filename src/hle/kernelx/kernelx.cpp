// kernelx.dll — the console kernel surface.
//
// Most kernelx exports share names and contracts with kernelbase/kernel32
// exports, so the module is declared with a host fallback chain and only the
// console-specific entry points need clean-room implementations here.
// Exports are added from public GDK documentation as the import report shows
// them being used (see logs/*_imports.txt, "stubbed:" lines under kernelx.dll).
// Memory-related exports land with Subsystem 2, threading with Subsystem 4.

#include "hle/shim_registry.h"

namespace gdk::hle::kernelx {

GDK_HLE_REGISTER {
  r.set_fallback("kernelx.dll", {"kernelbase.dll", "kernel32.dll", "ntdll.dll"});
};

}  // namespace gdk::hle::kernelx
