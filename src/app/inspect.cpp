// `gdkcompat inspect <image>`: static header/import dump. Reads only PE
// metadata (headers and directory tables); code and data are never examined.

#include "app/inspect.h"

#include "common/strings.h"
#include "loader/pe_image.h"

#include <algorithm>
#include <cstdio>
#include <format>
#include <iostream>

namespace gdk::app {

int inspect_image(const std::filesystem::path& path, bool list_symbols) {
  auto file = pe::MappedFile::open(path);
  auto v = pe::ImageView::parse(file.data(), file.size(), pe::Layout::file);
  const auto& fh = v.file_header();
  const auto& oh = v.opt();
  auto& out = std::cout;

  out << std::format("{}\n", path.string());
  out << std::format("  file size        {} bytes\n", file.size());
  out << std::format("  machine          {} ({:#06x})\n", pe::machine_name(fh.Machine), fh.Machine);
  out << std::format("  type             {}\n", v.is_dll() ? "DLL" : "executable");
  out << std::format("  subsystem        {} ({})\n", pe::subsystem_name(oh.Subsystem), oh.Subsystem);
  out << std::format("  linker / os      {}.{} / {}.{}\n", oh.MajorLinkerVersion, oh.MinorLinkerVersion,
                     oh.MajorOperatingSystemVersion, oh.MinorOperatingSystemVersion);
  out << std::format("  image base       {:#x}\n", oh.ImageBase);
  out << std::format("  size of image    {:#x} ({} MiB)\n", oh.SizeOfImage, oh.SizeOfImage >> 20);
  out << std::format("  entry point rva  {:#x}\n", oh.AddressOfEntryPoint);
  out << std::format("  stack            reserve {:#x} / commit {:#x}\n", oh.SizeOfStackReserve, oh.SizeOfStackCommit);
  out << std::format("  dll flags        {:#06x}{}{}{}{}\n", oh.DllCharacteristics,
                     oh.DllCharacteristics & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE ? " dynamic-base" : "",
                     oh.DllCharacteristics & IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA ? " high-entropy-va" : "",
                     oh.DllCharacteristics & IMAGE_DLLCHARACTERISTICS_NX_COMPAT ? " nx" : "",
                     oh.DllCharacteristics & IMAGE_DLLCHARACTERISTICS_GUARD_CF ? " cfg" : "");
  out << std::format("  relocations      {}\n",
                     (fh.Characteristics & IMAGE_FILE_RELOCS_STRIPPED) ? "stripped" : "present");

  out << "\n  sections\n";
  for (const auto& s : v.sections())
    out << std::format("    {:<8} rva {:#010x} vsize {:#010x} raw {:#010x} @ {:#010x}  {}{}{}\n", pe::section_name(s),
                       s.VirtualAddress, s.Misc.VirtualSize, s.SizeOfRawData, s.PointerToRawData,
                       s.Characteristics & IMAGE_SCN_MEM_READ ? "r" : "-", s.Characteristics & IMAGE_SCN_MEM_WRITE ? "w" : "-",
                       s.Characteristics & IMAGE_SCN_MEM_EXECUTE ? "x" : "-");

  out << "\n  data directories\n";
  for (unsigned i = 0; i < IMAGE_NUMBEROF_DIRECTORY_ENTRIES; ++i)
    if (auto d = v.dir(i); d.VirtualAddress)
      out << std::format("    {:<14} rva {:#010x} size {:#x}\n", pe::directory_name(i), d.VirtualAddress, d.Size);

  auto tls = pe::parse_tls(v);
  if (tls.present)
    out << std::format("\n  tls              template {} bytes + {} zero-fill, align {}, {} callback(s)\n",
                       tls.template_size, tls.zero_fill, tls.alignment, tls.callback_rvas.size());
  auto ex = pe::parse_exceptions(v);
  out << std::format("  unwind entries   {}\n", ex.count);
  auto lc = pe::parse_load_config(v);
  if (lc.present)
    out << std::format("  load config      size {} cookie-rva {:#x} guard-flags {:#x}\n", lc.size, lc.security_cookie_rva,
                       lc.guard_flags);
  auto exports = pe::parse_exports(v);
  if (!exports.by_index.empty())
    out << std::format("  exports          {} ({} named) '{}'\n", exports.by_index.size(), exports.by_name.size(),
                       exports.dll_name);

  auto imports = pe::parse_imports(v);
  size_t total = 0;
  for (const auto& m : imports) total += m.symbols.size();
  out << std::format("\n  imports          {} modules, {} symbols\n", imports.size(), total);
  for (const auto& m : imports) {
    out << std::format("    {:<48} {:>5}{}\n", m.dll, m.symbols.size(), m.delay ? "  (delay)" : "");
    if (list_symbols)
      for (const auto& s : m.symbols) out << std::format("        {}\n", s.display());
  }
  return 0;
}

}  // namespace gdk::app
