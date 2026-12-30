#include "loader/pe_image.h"

#include "common/strings.h"

#include <algorithm>
#include <cstring>
#include <format>

namespace gdk::pe {

// ---- MappedFile ---------------------------------------------------------------

MappedFile MappedFile::open(const std::filesystem::path& path) {
  MappedFile f;
  f.file_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (f.file_ == INVALID_HANDLE_VALUE)
    throw PeError(std::format("cannot open '{}' (error {})", path.string(), GetLastError()));
  LARGE_INTEGER size{};
  if (!GetFileSizeEx(f.file_, &size) || size.QuadPart == 0)
    throw PeError(std::format("'{}' is empty or unreadable", path.string()));
  f.size_ = size_t(size.QuadPart);
  f.mapping_ = CreateFileMappingW(f.file_, nullptr, PAGE_READONLY, 0, 0, nullptr);
  if (!f.mapping_) throw PeError(std::format("CreateFileMapping failed for '{}' (error {})", path.string(), GetLastError()));
  f.data_ = static_cast<const uint8_t*>(MapViewOfFile(f.mapping_, FILE_MAP_READ, 0, 0, 0));
  if (!f.data_) throw PeError(std::format("MapViewOfFile failed for '{}' (error {})", path.string(), GetLastError()));
  return f;
}

MappedFile::MappedFile(MappedFile&& other) noexcept { *this = std::move(other); }

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
  if (this != &other) {
    reset();
    std::swap(file_, other.file_);
    std::swap(mapping_, other.mapping_);
    std::swap(data_, other.data_);
    std::swap(size_, other.size_);
  }
  return *this;
}

MappedFile::~MappedFile() { reset(); }

void MappedFile::reset() noexcept {
  if (data_) UnmapViewOfFile(data_);
  if (mapping_) CloseHandle(mapping_);
  if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
  data_ = nullptr;
  mapping_ = nullptr;
  file_ = INVALID_HANDLE_VALUE;
  size_ = 0;
}

// ---- ImageView ----------------------------------------------------------------

ImageView ImageView::parse(const uint8_t* data, size_t size, Layout layout) {
  if (!data || size < sizeof(IMAGE_DOS_HEADER)) throw PeError("image too small for a DOS header");
  auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(data);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) throw PeError("missing 'MZ' signature");
  if (dos->e_lfanew < 0 || size < sizeof(IMAGE_NT_HEADERS64) || size_t(dos->e_lfanew) > size - sizeof(IMAGE_NT_HEADERS64))
    throw PeError("e_lfanew points outside the image");
  auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(data + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) throw PeError("missing 'PE\\0\\0' signature");
  if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) throw PeError("not a PE32+ (64-bit) image");
  if (nt->FileHeader.SizeOfOptionalHeader < offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory))
    throw PeError("optional header is truncated");

  size_t sec_off = size_t(dos->e_lfanew) + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt->FileHeader.SizeOfOptionalHeader;
  size_t nsec = nt->FileHeader.NumberOfSections;
  if (sec_off > size || nsec > (size - sec_off) / sizeof(IMAGE_SECTION_HEADER)) throw PeError("section table out of bounds");
  if (layout == Layout::mapped && size < nt->OptionalHeader.SizeOfImage) throw PeError("mapped view smaller than SizeOfImage");

  ImageView v;
  v.data_ = data;
  v.size_ = size;
  v.layout_ = layout;
  v.nt_ = nt;
  v.sections_ = {reinterpret_cast<const IMAGE_SECTION_HEADER*>(data + sec_off), nsec};
  return v;
}

IMAGE_DATA_DIRECTORY ImageView::dir(unsigned index) const noexcept {
  const auto& o = opt();
  size_t max_by_header =
      (file_header().SizeOfOptionalHeader - offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory)) / sizeof(IMAGE_DATA_DIRECTORY);
  if (index >= o.NumberOfRvaAndSizes || index >= max_by_header || index >= IMAGE_NUMBEROF_DIRECTORY_ENTRIES) return {};
  return o.DataDirectory[index];
}

std::optional<ImageView::Location> ImageView::locate(uint32_t rva) const noexcept {
  if (layout_ == Layout::mapped) {
    if (rva >= size_) return std::nullopt;
    return Location{rva, size_ - rva};
  }
  const size_t headers = std::min<size_t>(opt().SizeOfHeaders, size_);
  if (rva < headers) return Location{rva, headers - rva};
  for (const auto& s : sections_) {
    uint32_t vsize = s.Misc.VirtualSize ? s.Misc.VirtualSize : s.SizeOfRawData;
    uint32_t extent = std::max<uint32_t>(vsize, s.SizeOfRawData);
    if (rva < s.VirtualAddress || rva - s.VirtualAddress >= extent) continue;
    uint32_t delta = rva - s.VirtualAddress;
    if (delta >= s.SizeOfRawData) return std::nullopt;  // in zero-fill, no file bytes
    uint64_t off = uint64_t(s.PointerToRawData) + delta;
    if (off >= size_) return std::nullopt;
    uint64_t avail = std::min<uint64_t>(s.SizeOfRawData - delta, size_ - off);
    return Location{size_t(off), size_t(avail)};
  }
  return std::nullopt;
}

const uint8_t* ImageView::ptr(uint32_t rva, size_t len) const noexcept {
  auto loc = locate(rva);
  if (!loc || loc->available < len) return nullptr;
  return data_ + loc->offset;
}

std::optional<std::string_view> ImageView::cstr(uint32_t rva, size_t max_len) const noexcept {
  auto loc = locate(rva);
  if (!loc) return std::nullopt;
  const char* p = reinterpret_cast<const char*>(data_ + loc->offset);
  size_t n = std::min(loc->available, max_len);
  const void* nul = std::memchr(p, 0, n);
  if (!nul) return std::nullopt;
  return std::string_view(p, size_t(static_cast<const char*>(nul) - p));
}

std::optional<uint32_t> ImageView::va_to_rva(uint64_t va) const noexcept {
  uint64_t base = image_base();
  if (va < base || va - base >= opt().SizeOfImage) return std::nullopt;
  return uint32_t(va - base);
}

std::optional<size_t> ImageView::rva_to_file_offset(uint32_t rva) const noexcept {
  auto loc = locate(rva);
  if (!loc) return std::nullopt;
  return loc->offset;
}

// ---- Imports --------------------------------------------------------------------

std::string ImportSymbol::display() const { return by_ordinal ? std::format("#{}", ordinal) : name; }

namespace {

constexpr size_t kMaxModules = 4096;
constexpr size_t kMaxThunks = 1u << 20;

void read_thunks(const ImageView& v, uint32_t lookup_rva, uint32_t iat_rva, std::vector<ImportSymbol>& out,
                 std::string_view dll) {
  for (size_t i = 0;; ++i) {
    if (i >= kMaxThunks) throw PeError(std::format("import thunk table for '{}' is unterminated", dll));
    auto* thunk = v.get<uint64_t>(uint32_t(lookup_rva + i * 8));
    if (!thunk) throw PeError(std::format("import thunk for '{}' out of bounds", dll));
    if (*thunk == 0) break;
    ImportSymbol s;
    s.iat_rva = uint32_t(iat_rva + i * 8);
    if (*thunk & IMAGE_ORDINAL_FLAG64) {
      s.by_ordinal = true;
      s.ordinal = uint16_t(*thunk & 0xFFFF);
    } else {
      uint32_t hint_rva = uint32_t(*thunk & 0x7FFFFFFF);
      auto* hint = v.get<uint16_t>(hint_rva);
      auto name = v.cstr(hint_rva + 2);
      if (!hint || !name) throw PeError(std::format("import name for '{}' out of bounds", dll));
      s.hint = *hint;
      s.name = std::string(*name);
    }
    out.push_back(std::move(s));
  }
}

}  // namespace

std::vector<ImportModule> parse_imports(const ImageView& v) {
  std::vector<ImportModule> mods;

  if (auto d = v.dir(IMAGE_DIRECTORY_ENTRY_IMPORT); d.VirtualAddress) {
    for (size_t i = 0;; ++i) {
      if (i >= kMaxModules) throw PeError("import directory is unterminated");
      auto* desc = v.get<IMAGE_IMPORT_DESCRIPTOR>(uint32_t(d.VirtualAddress + i * sizeof(IMAGE_IMPORT_DESCRIPTOR)));
      if (!desc) throw PeError("import descriptor out of bounds");
      if (desc->Name == 0 && desc->FirstThunk == 0) break;
      auto name = v.cstr(desc->Name, 512);
      if (!name) throw PeError("import DLL name out of bounds");
      ImportModule m;
      m.dll = std::string(*name);
      uint32_t lookup = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
      read_thunks(v, lookup, desc->FirstThunk, m.symbols, m.dll);
      mods.push_back(std::move(m));
    }
  }

  if (auto d = v.dir(IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT); d.VirtualAddress) {
    for (size_t i = 0;; ++i) {
      if (i >= kMaxModules) throw PeError("delay-import directory is unterminated");
      auto* desc = v.get<IMAGE_DELAYLOAD_DESCRIPTOR>(uint32_t(d.VirtualAddress + i * sizeof(IMAGE_DELAYLOAD_DESCRIPTOR)));
      if (!desc) throw PeError("delay-import descriptor out of bounds");
      if (desc->DllNameRVA == 0) break;
      // Pre-VC7 descriptors store VAs instead of RVAs.
      auto fix = [&](uint32_t x) -> uint32_t {
        if (desc->Attributes.RvaBased || x == 0) return x;
        return v.va_to_rva(x).value_or(0);
      };
      auto name = v.cstr(fix(desc->DllNameRVA), 512);
      if (!name) throw PeError("delay-import DLL name out of bounds");
      ImportModule m;
      m.dll = std::string(*name);
      m.delay = true;
      m.module_handle_rva = fix(desc->ModuleHandleRVA);
      read_thunks(v, fix(desc->ImportNameTableRVA), fix(desc->ImportAddressTableRVA), m.symbols, m.dll);
      mods.push_back(std::move(m));
    }
  }
  return mods;
}

// ---- Exports --------------------------------------------------------------------

const ExportTable::Entry* ExportTable::find(std::string_view name) const {
  auto it = by_name.find(std::string(name));
  if (it == by_name.end() || it->second >= by_index.size()) return nullptr;
  const Entry& e = by_index[it->second];
  return (e.rva || !e.forwarder.empty()) ? &e : nullptr;
}

const ExportTable::Entry* ExportTable::find_ordinal(uint32_t ordinal) const {
  if (ordinal < ordinal_base || ordinal - ordinal_base >= by_index.size()) return nullptr;
  const Entry& e = by_index[ordinal - ordinal_base];
  return (e.rva || !e.forwarder.empty()) ? &e : nullptr;
}

ExportTable parse_exports(const ImageView& v) {
  ExportTable t;
  auto d = v.dir(IMAGE_DIRECTORY_ENTRY_EXPORT);
  if (!d.VirtualAddress) return t;
  auto* ed = v.get<IMAGE_EXPORT_DIRECTORY>(d.VirtualAddress);
  if (!ed) throw PeError("export directory out of bounds");
  if (ed->NumberOfFunctions > 0x10000 || ed->NumberOfNames > ed->NumberOfFunctions)
    throw PeError("export directory has implausible counts");
  if (auto n = v.cstr(ed->Name, 512)) t.dll_name = std::string(*n);
  t.ordinal_base = ed->Base;
  if (ed->NumberOfFunctions == 0) return t;

  auto* funcs = v.get<uint32_t>(ed->AddressOfFunctions, ed->NumberOfFunctions);
  if (!funcs) throw PeError("export address table out of bounds");
  t.by_index.resize(ed->NumberOfFunctions);
  for (uint32_t i = 0; i < ed->NumberOfFunctions; ++i) {
    uint32_t rva = funcs[i];
    t.by_index[i].rva = rva;
    if (rva >= d.VirtualAddress && rva - d.VirtualAddress < d.Size) {
      if (auto fwd = v.cstr(rva, 512)) t.by_index[i].forwarder = std::string(*fwd);
    }
  }
  if (ed->NumberOfNames) {
    auto* names = v.get<uint32_t>(ed->AddressOfNames, ed->NumberOfNames);
    auto* ords = v.get<uint16_t>(ed->AddressOfNameOrdinals, ed->NumberOfNames);
    if (!names || !ords) throw PeError("export name tables out of bounds");
    t.by_name.reserve(ed->NumberOfNames);
    for (uint32_t i = 0; i < ed->NumberOfNames; ++i)
      if (auto n = v.cstr(names[i], 1024)) t.by_name.emplace(std::string(*n), ords[i]);
  }
  return t;
}

// ---- TLS / load config / exceptions ---------------------------------------------

TlsInfo parse_tls(const ImageView& v) {
  TlsInfo info;
  auto d = v.dir(IMAGE_DIRECTORY_ENTRY_TLS);
  if (!d.VirtualAddress) return info;
  auto* t = v.get<IMAGE_TLS_DIRECTORY64>(d.VirtualAddress);
  if (!t) throw PeError("TLS directory out of bounds");
  info.present = true;
  if (t->StartAddressOfRawData) {
    if (t->EndAddressOfRawData < t->StartAddressOfRawData) throw PeError("TLS template end precedes start");
    auto start = v.va_to_rva(t->StartAddressOfRawData);
    if (!start) throw PeError("TLS template start outside the image");
    info.template_rva = *start;
    info.template_size = uint32_t(t->EndAddressOfRawData - t->StartAddressOfRawData);
  }
  info.zero_fill = t->SizeOfZeroFill;
  if (t->AddressOfIndex) info.index_rva = v.va_to_rva(t->AddressOfIndex).value_or(0);
  if (uint32_t a = (t->Characteristics & IMAGE_SCN_ALIGN_MASK) >> 20) info.alignment = 1u << (a - 1);
  if (t->AddressOfCallBacks) {
    auto arr = v.va_to_rva(t->AddressOfCallBacks);
    if (!arr) throw PeError("TLS callback array outside the image");
    for (uint32_t i = 0; i < 1024; ++i) {
      auto* cb = v.get<uint64_t>(*arr + i * 8);
      if (!cb || *cb == 0) break;
      if (auto rva = v.va_to_rva(*cb)) info.callback_rvas.push_back(*rva);
    }
  }
  return info;
}

LoadConfigInfo parse_load_config(const ImageView& v) {
  LoadConfigInfo info;
  auto d = v.dir(IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG);
  if (!d.VirtualAddress) return info;
  auto* size = v.get<uint32_t>(d.VirtualAddress);
  if (!size) return info;
  info.present = true;
  info.size = *size;
  auto field = [&](size_t offset, size_t width) -> const uint8_t* {
    if (info.size < offset + width) return nullptr;
    return v.ptr(uint32_t(d.VirtualAddress + offset), width);
  };
  if (auto* p = field(offsetof(IMAGE_LOAD_CONFIG_DIRECTORY64, SecurityCookie), 8)) {
    uint64_t va;
    std::memcpy(&va, p, 8);
    if (va) info.security_cookie_rva = v.va_to_rva(va).value_or(0);
  }
  if (auto* p = field(offsetof(IMAGE_LOAD_CONFIG_DIRECTORY64, GuardCFCheckFunctionPointer), 8)) {
    uint64_t va;
    std::memcpy(&va, p, 8);
    if (va) info.guard_check_rva = v.va_to_rva(va).value_or(0);
  }
  if (auto* p = field(offsetof(IMAGE_LOAD_CONFIG_DIRECTORY64, GuardFlags), 4)) std::memcpy(&info.guard_flags, p, 4);
  return info;
}

ExceptionInfo parse_exceptions(const ImageView& v) {
  auto d = v.dir(IMAGE_DIRECTORY_ENTRY_EXCEPTION);
  if (!d.VirtualAddress || d.Size < sizeof(RUNTIME_FUNCTION)) return {};
  uint32_t count = d.Size / sizeof(RUNTIME_FUNCTION);
  if (!v.get<RUNTIME_FUNCTION>(d.VirtualAddress, count)) throw PeError("exception directory out of bounds");
  return {d.VirtualAddress, count};
}

// ---- Names -------------------------------------------------------------------------

std::string section_name(const IMAGE_SECTION_HEADER& s) {
  const char* n = reinterpret_cast<const char*>(s.Name);
  return std::string(n, strnlen(n, IMAGE_SIZEOF_SHORT_NAME));
}

const char* machine_name(uint16_t machine) noexcept {
  switch (machine) {
    case IMAGE_FILE_MACHINE_AMD64: return "x86-64";
    case IMAGE_FILE_MACHINE_I386: return "x86";
    case IMAGE_FILE_MACHINE_ARM64: return "ARM64";
    default: return "unknown";
  }
}

const char* subsystem_name(uint16_t subsystem) noexcept {
  switch (subsystem) {
    case IMAGE_SUBSYSTEM_WINDOWS_GUI: return "Windows GUI";
    case IMAGE_SUBSYSTEM_WINDOWS_CUI: return "Windows console";
    case IMAGE_SUBSYSTEM_NATIVE: return "native";
    case IMAGE_SUBSYSTEM_XBOX: return "Xbox";
    default: return "other";
  }
}

const char* directory_name(unsigned index) noexcept {
  static constexpr const char* names[] = {"export", "import", "resource", "exception", "security", "basereloc",
                                          "debug", "architecture", "globalptr", "tls", "load_config", "bound_import",
                                          "iat", "delay_import", "com_descriptor", "reserved"};
  return index < 16 ? names[index] : "?";
}

}  // namespace gdk::pe
