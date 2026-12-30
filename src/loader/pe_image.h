#pragma once
// Bounds-checked, read-only PE32+ parsing. Every accessor validates RVAs
// against either the raw file layout (section raw data) or the mapped layout
// (SizeOfImage), so malformed or truncated images fail with PeError instead of
// faulting the host.

#include "common/win.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gdk::pe {

class PeError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// RAII read-only file mapping (plain data mapping, not SEC_IMAGE).
class MappedFile {
 public:
  static MappedFile open(const std::filesystem::path& path);

  MappedFile() = default;
  MappedFile(MappedFile&& other) noexcept;
  MappedFile& operator=(MappedFile&& other) noexcept;
  MappedFile(const MappedFile&) = delete;
  MappedFile& operator=(const MappedFile&) = delete;
  ~MappedFile();

  const uint8_t* data() const noexcept { return data_; }
  size_t size() const noexcept { return size_; }

 private:
  void reset() noexcept;
  HANDLE file_ = INVALID_HANDLE_VALUE;
  HANDLE mapping_ = nullptr;
  const uint8_t* data_ = nullptr;
  size_t size_ = 0;
};

enum class Layout { file, mapped };

class ImageView {
 public:
  ImageView() = default;
  static ImageView parse(const uint8_t* data, size_t size, Layout layout);

  Layout layout() const noexcept { return layout_; }
  const uint8_t* data() const noexcept { return data_; }
  size_t size() const noexcept { return size_; }
  bool valid() const noexcept { return nt_ != nullptr; }

  const IMAGE_NT_HEADERS64& nt() const noexcept { return *nt_; }
  const IMAGE_FILE_HEADER& file_header() const noexcept { return nt_->FileHeader; }
  const IMAGE_OPTIONAL_HEADER64& opt() const noexcept { return nt_->OptionalHeader; }
  std::span<const IMAGE_SECTION_HEADER> sections() const noexcept { return sections_; }
  uint64_t image_base() const noexcept { return nt_->OptionalHeader.ImageBase; }
  bool is_dll() const noexcept { return (nt_->FileHeader.Characteristics & IMAGE_FILE_DLL) != 0; }

  IMAGE_DATA_DIRECTORY dir(unsigned index) const noexcept;
  const uint8_t* ptr(uint32_t rva, size_t len) const noexcept;
  template <class T>
  const T* get(uint32_t rva, size_t count = 1) const noexcept {
    if (count == 0 || count > SIZE_MAX / sizeof(T)) return nullptr;
    return reinterpret_cast<const T*>(ptr(rva, sizeof(T) * count));
  }
  std::optional<std::string_view> cstr(uint32_t rva, size_t max_len = 4096) const noexcept;
  // Absolute VA (as stored in TLS / load-config directories) -> RVA, using the
  // ImageBase currently in the headers (the mapper rewrites it after relocation).
  std::optional<uint32_t> va_to_rva(uint64_t va) const noexcept;
  std::optional<size_t> rva_to_file_offset(uint32_t rva) const noexcept;

 private:
  struct Location {
    size_t offset;
    size_t available;
  };
  std::optional<Location> locate(uint32_t rva) const noexcept;

  const uint8_t* data_ = nullptr;
  size_t size_ = 0;
  Layout layout_ = Layout::file;
  const IMAGE_NT_HEADERS64* nt_ = nullptr;
  std::span<const IMAGE_SECTION_HEADER> sections_;
};

// ---- Directory parsers ------------------------------------------------------

struct ImportSymbol {
  std::string name;  // empty when imported by ordinal
  uint16_t hint = 0;
  uint16_t ordinal = 0;
  bool by_ordinal = false;
  uint32_t iat_rva = 0;  // slot the loader writes the resolved address into
  std::string display() const;
};

struct ImportModule {
  std::string dll;  // as written in the image
  bool delay = false;
  uint32_t module_handle_rva = 0;  // delay-load only: HMODULE cell
  std::vector<ImportSymbol> symbols;
};

// Regular imports first, then delay-load imports (bound eagerly by the loader).
std::vector<ImportModule> parse_imports(const ImageView& view);

struct ExportTable {
  struct Entry {
    uint32_t rva = 0;
    std::string forwarder;  // "OTHERDLL.Symbol" / "OTHERDLL.#12" when forwarded
  };
  std::string dll_name;
  uint32_t ordinal_base = 0;
  std::vector<Entry> by_index;  // index = ordinal - ordinal_base
  std::unordered_map<std::string, uint32_t> by_name;

  const Entry* find(std::string_view name) const;
  const Entry* find_ordinal(uint32_t ordinal) const;
};
ExportTable parse_exports(const ImageView& view);

struct TlsInfo {
  bool present = false;
  uint32_t template_rva = 0;
  uint32_t template_size = 0;
  uint32_t zero_fill = 0;
  uint32_t index_rva = 0;  // the image's _tls_index variable
  uint32_t alignment = 0;
  std::vector<uint32_t> callback_rvas;
};
TlsInfo parse_tls(const ImageView& view);

struct LoadConfigInfo {
  bool present = false;
  uint32_t size = 0;
  uint32_t security_cookie_rva = 0;
  uint32_t guard_flags = 0;
  uint32_t guard_check_rva = 0;  // GuardCFCheckFunctionPointer cell
};
LoadConfigInfo parse_load_config(const ImageView& view);

struct ExceptionInfo {
  uint32_t rva = 0;
  uint32_t count = 0;  // RUNTIME_FUNCTION entries
};
ExceptionInfo parse_exceptions(const ImageView& view);

std::string section_name(const IMAGE_SECTION_HEADER& section);
const char* machine_name(uint16_t machine) noexcept;
const char* subsystem_name(uint16_t subsystem) noexcept;
const char* directory_name(unsigned index) noexcept;

}  // namespace gdk::pe
