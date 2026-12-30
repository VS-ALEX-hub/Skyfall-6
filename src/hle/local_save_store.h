// (2026-12-24) What the offline user's XGameSave calls keep, as plain files on this computer: a container is a folder, a blob a file in it. Nothing is sent anywhere.
// Names are written with %XX for what a file name cannot hold. An update counts whole or not at all, as the interface promises: the new blobs are written beside the
// old ones first (~w-<name>), then the list of what is to happen (~commit), and only then does each take its place; a run that ends in between is settled at the next look.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gdk::hle::saves {
namespace fs = std::filesystem;
// XGameSave.h: E_GS_INVALID_CONTAINER_NAME, _UPDATE_TOO_BIG, _QUOTA_EXCEEDED, _PROVIDED_BUFFER_TOO_SMALL, _BLOB_NOT_FOUND; the last: E_FAIL
enum : uint32_t { kOk = 0, kBadName = 0x80830001u, kTooBig = 0x80830005u, kOverQuota = 0x80830006u, kSmallBuffer = 0x80830007u, kNoBlob = 0x80830008u, kFailed = 0x80004005u };
inline constexpr uint64_t kMostUpdate = 16ull << 20, kQuota = 256ull << 20;  // the interface's limits
using Update = std::map<std::string, std::optional<std::vector<uint8_t>>>;    // blob -> its new contents; none: to be deleted
struct Blob { std::string name; uint64_t size = 0; };
struct BlobOut { const char* name; uint32_t size; uint8_t* data; };  // XGameSaveBlob
static_assert(sizeof(BlobOut) == 24);

inline std::wstring file_of(std::string_view name) {
  std::wstring f;
  for (size_t k = 0; k < name.size(); ++k) {
    const auto c = static_cast<unsigned char>(name[k]);
    const bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-' || (c == '.' && k && k + 1 < name.size());
    if (plain) f += wchar_t(c);
    else f += std::format(L"%{:02X}", unsigned(c));
  }
  return f;
}
inline std::string name_of(std::wstring_view file) {
  std::string n;
  const auto hex = [](wchar_t c) { return c >= L'0' && c <= L'9' ? int(c - L'0') : c >= L'A' && c <= L'F' ? int(c - L'A') + 10 : -1; };
  for (size_t k = 0; k < file.size(); ++k) {
    if (file[k] == L'%' && k + 2 < file.size() && hex(file[k + 1]) >= 0 && hex(file[k + 2]) >= 0) n += char(hex(file[k + 1]) * 16 + hex(file[k + 2])), k += 2;
    else n += file[k] < 128 ? char(file[k]) : '?';
  }
  return n;
}
inline bool own_file(const fs::path& p) { return p.filename().wstring().starts_with(L"~"); }  // not a blob: `file_of` never begins with it
inline bool write_file(const fs::path& p, const void* data, size_t bytes) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  if (bytes) f.write(static_cast<const char*>(data), std::streamsize(bytes));
  f.close();
  return bool(f);
}
// What an update that was cut short has left: carried out when its list was complete, taken away when not. False: a file is held by somebody, to be tried again.
inline bool settle(const fs::path& dir) {
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return true;
  bool all = true, listed = false;
  {
    std::ifstream plan(dir / L"~commit", std::ios::binary);
    for (std::string line; plan && std::getline(plan, line);) {
      listed = true;
      if (line.size() < 3) continue;
      const std::wstring f(line.begin() + 2, line.end());
      if (line[0] == 'd') fs::remove(dir / f, ec);
      else if (fs::exists(dir / (L"~w-" + f), ec)) fs::rename(dir / (L"~w-" + f), dir / f, ec);
      all = all && !ec, ec.clear();
    }
  }
  if (listed && !all) return false;
  std::vector<fs::path> rest;
  for (const auto& e : fs::directory_iterator(dir, ec)) if (own_file(e.path())) rest.push_back(e.path());
  std::sort(rest.begin(), rest.end(), [](const fs::path& a, const fs::path& b) { return (a.filename() == L"~commit") > (b.filename() == L"~commit"); });  // the list first
  for (const auto& p : rest) fs::remove(p, ec);
  return true;
}
inline uint32_t commit(const fs::path& dir, const Update& u) {
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (!fs::is_directory(dir, ec) || !settle(dir)) return kFailed;
  std::string plan;
  for (const auto& [name, data] : u) {
    const std::wstring f = file_of(name);
    if (data && !write_file(dir / (L"~w-" + f), data->data(), data->size())) return settle(dir), kFailed;
    plan += data ? "w " : "d ";
    for (wchar_t c : f) plan += char(c);
    plan += '\n';
  }
  if (plan.empty()) return kOk;
  if (!write_file(dir / L"~plan", plan.data(), plan.size())) return settle(dir), kFailed;
  fs::rename(dir / L"~plan", dir / L"~commit", ec);
  if (ec) return settle(dir), kFailed;
  return settle(dir) ? kOk : kFailed;
}
inline std::vector<Blob> blobs(const fs::path& dir, std::string_view prefix = {}) {
  std::error_code ec;
  std::vector<Blob> r;
  if (fs::is_directory(dir, ec))
    for (const auto& e : fs::directory_iterator(dir, ec))
      if (e.is_regular_file(ec) && !own_file(e.path()))
        if (Blob b{name_of(e.path().filename().wstring()), e.file_size(ec)}; b.name.starts_with(prefix)) r.push_back(std::move(b));
  std::sort(r.begin(), r.end(), [](const Blob& a, const Blob& b) { return a.name < b.name; });
  return r;
}
inline uint64_t used(const fs::path& provider) {  // bytes of all its containers
  std::error_code ec;
  uint64_t n = 0;
  for (const auto& e : fs::directory_iterator(provider, ec)) if (e.is_directory(ec)) for (const Blob& b : blobs(e.path())) n += b.size;
  return n;
}
// The blobs named (none: all of them) and the room they take in the caller's buffer: an XGameSaveBlob each, its name with the ending zero, its data.
inline uint32_t select(const fs::path& dir, const std::optional<std::vector<std::string>>& names, std::vector<Blob>& to, size_t& bytes) {
  const auto there = blobs(dir);
  to.clear(), bytes = 0;
  if (!names) to = there;
  else for (const auto& n : *names) {
    const auto it = std::find_if(there.begin(), there.end(), [&](const Blob& b) { return b.name == n; });
    if (it == there.end()) return kNoBlob;
    to.push_back(*it);
  }
  for (const Blob& b : to) bytes += sizeof(BlobOut) + b.name.size() + 1 + size_t(b.size);
  return kOk;
}
inline uint32_t read_into(const fs::path& dir, const std::vector<Blob>& list, void* buffer, size_t bytes) {
  size_t need = 0;
  for (const Blob& b : list) need += sizeof(BlobOut) + b.name.size() + 1 + size_t(b.size);
  if (bytes < need || (need && !buffer)) return kSmallBuffer;
  auto* const out = static_cast<BlobOut*>(buffer);
  uint8_t* at = static_cast<uint8_t*>(buffer) + list.size() * sizeof(BlobOut);
  for (size_t k = 0; k < list.size(); ++k) {
    std::ifstream f(dir / file_of(list[k].name), std::ios::binary);
    if (!f || (list[k].size && !f.read(reinterpret_cast<char*>(at), std::streamsize(list[k].size)))) return kNoBlob;
    out[k].size = uint32_t(list[k].size), out[k].data = at, at += list[k].size;
  }
  for (size_t k = 0; k < list.size(); ++k) std::memcpy(at, list[k].name.c_str(), list[k].name.size() + 1), out[k].name = reinterpret_cast<const char*>(at), at += list[k].name.size() + 1;
  return kOk;
}
}  // namespace gdk::hle::saves
