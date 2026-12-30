// M34: the local XGameSave container scan behind GDK_LOCAL_SAVES_QUERY (gdkcompat selftest-local-saves).
#include <windows.h>

#include "hle/local_save_store.h"
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace gdk::hle {
struct LocalContainer {
  std::string name;
  uint32_t blobs = 0;
  uint64_t bytes = 0;
  int64_t modified = 0;
};
int local_save_containers(const std::wstring& folder, const std::string& match, bool exact, const std::function<bool(const LocalContainer&)>& each);
bool parse_title_id(const std::string& config_text, uint32_t& id);
}  // namespace gdk::hle

namespace gdk::app {
namespace {
int g_fail = 0;
void expect(bool ok, const std::string& what) {
  std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
  if (!ok) ++g_fail;
}
}  // namespace

int selftest_local_saves() {
  std::printf("local saves (container queries)\n");
  namespace fs = std::filesystem;
  wchar_t tmp[MAX_PATH] = {};
  GetTempPathW(MAX_PATH, tmp);
  const fs::path root = fs::path(tmp) / std::format(L"gdkcompat-selftest-saves-{}", GetCurrentProcessId());
  std::error_code ec;
  fs::remove_all(root, ec);
  fs::create_directories(root);
  std::vector<std::string> seen;
  auto collect = [&](const hle::LocalContainer& c) { seen.push_back(std::format("{}:{}:{}", c.name, c.blobs, c.bytes)); return true; };
  // empty store: nothing found, no callback (the documented "only one result if found")
  int n = hle::local_save_containers(root.wstring(), "profile", true, collect);
  expect(n == 0 && seen.empty(), "empty store: GetContainerInfo finds nothing and calls no callback");
  n = hle::local_save_containers(root.wstring(), "", false, collect);
  expect(n == 0 && seen.empty(), "empty store: enumeration finds nothing");
  // two containers with blobs
  fs::create_directories(root / "profile");
  fs::create_directories(root / "progress_1");
  std::ofstream(root / "profile" / "a.bin", std::ios::binary) << std::string(10, 'x');
  std::ofstream(root / "profile" / "b.bin", std::ios::binary) << std::string(5, 'y');
  std::ofstream(root / "progress_1" / "c.bin", std::ios::binary) << std::string(7, 'z');
  seen.clear();
  n = hle::local_save_containers(root.wstring(), "profile", true, collect);
  expect(n == 1 && seen.size() == 1 && seen[0] == "profile:2:15", std::format("GetContainerInfo(profile): {} found, {}", n, seen.empty() ? "-" : seen[0]));
  seen.clear();
  n = hle::local_save_containers(root.wstring(), "", false, collect);
  expect(n == 2 && seen.size() == 2 && seen[0] == "profile:2:15" && seen[1] == "progress_1:1:7", std::format("enumeration: {} found, sorted, blob counts and sizes", n));
  seen.clear();
  n = hle::local_save_containers(root.wstring(), "prog", false, collect);
  expect(n == 1 && seen.size() == 1 && seen[0] == "progress_1:1:7", "enumeration by name prefix");
  int calls = 0;
  n = hle::local_save_containers(root.wstring(), "", false, [&](const hle::LocalContainer&) { ++calls; return false; });
  expect(n == 2 && calls == 1, "a callback returning false stops the enumeration");
  seen.clear();
  n = hle::local_save_containers(root.wstring(), "prof", true, collect);
  expect(n == 0 && seen.empty(), "GetContainerInfo matches the exact name only");
  expect(hle::local_save_containers((root / "missing").wstring(), "", false, collect) == -1, "an unreadable folder reports failure");
  {  // (2026-12-24) the store: updates, reading, an update cut short (hle/local_save_store.h)
    using namespace hle::saves;
    const fs::path box = root / file_of("slot/1 é..");
    expect(name_of(file_of("slot/1 é..")) == "slot/1 é.." && file_of("slot/1").find(L'/') == std::wstring::npos && file_of("..") == L"%2E%2E", "names survive the way into file names and back, and none leaves its folder");
    const auto bytes = [](std::string_view s) { return std::vector<uint8_t>(s.begin(), s.end()); };
    expect(commit(box, {{"head", bytes("abc")}, {"data.bin", bytes(std::string(100000, 'q'))}, {"empty", bytes("")}}) == kOk, "an update of three blobs");
    auto l = blobs(box);
    expect(l.size() == 3 && l[0].name == "data.bin" && l[0].size == 100000 && l[1].name == "empty" && l[2].size == 3, "they are there, sorted, with their sizes");
    expect(commit(box, {{"head", bytes("defg")}, {"empty", std::nullopt}, {"none", std::nullopt}}) == kOk && blobs(box).size() == 2, "one replaced, one deleted, one deleted that never was");
    std::vector<Blob> list;
    size_t need = 0;
    expect(select(box, std::nullopt, list, need) == kOk && need == 2 * 24 + 9 + 5 + 100000 + 4, std::format("room for all of them: {} bytes", need));
    std::vector<uint64_t> room(need / 8 + 1);
    expect(read_into(box, list, room.data(), need - 1) == kSmallBuffer, "a buffer one byte too small is refused");
    const auto* out = reinterpret_cast<const BlobOut*>(room.data());
    expect(read_into(box, list, room.data(), need) == kOk && std::string(out[1].name) == "head" && out[1].size == 4 && !std::memcmp(out[1].data, "defg", 4) && std::string(out[0].name) == "data.bin" &&
               out[0].data[99999] == 'q', "read back: names, sizes and contents");
    expect(select(box, std::vector<std::string>{"head", "missing"}, list, need) == kNoBlob, "a blob that is not there");
    expect(blobs(box, "da").size() == 1, "blobs by name prefix");
    std::ofstream(box / "~w-head", std::ios::binary) << "half";  // cut short before the list was complete: nothing of it counts
    expect(settle(box) && blobs(box).size() == 2 && fs::file_size(box / "head", ec) == 4 && !fs::exists(box / "~w-head", ec), "an update cut short before its list: the old state");
    std::ofstream(box / "~w-head", std::ios::binary) << "newer";
    std::ofstream(box / "~commit", std::ios::binary) << "w data.bin\nw head\nd other\n";  // ... and after it, with data.bin in its place already
    expect(settle(box) && fs::file_size(box / "head", ec) == 5 && fs::file_size(box / "data.bin", ec) == 100000 && !fs::exists(box / "~commit", ec), "one cut short after it: carried out");
    expect(used(root) >= 100005, "the quota counts what is there");
  }
  fs::remove_all(root, ec);
  // M34: the TitleId of a MicrosoftGame.config (GDK_LOCAL_TITLE_ID)
  uint32_t id = 0;
  const bool parsed = hle::parse_title_id("<Game><Identity Name=\"x\"/>\n  <TitleId>12AB34CD</TitleId>\n</Game>", id);
  expect(parsed && id == 0x12AB34CDu, std::format("TitleId parsed: 0x{:08X}", id));
  expect(hle::parse_title_id("<TitleId> 1234abcd </TitleId>", id) && id == 0x1234ABCDu, "TitleId with spaces and lower case");
  expect(!hle::parse_title_id("<Game><StoreId>9TESTTESTTES</StoreId></Game>", id), "no TitleId element: not answered");
  expect(!hle::parse_title_id("<TitleId>notahexid</TitleId>", id), "a non-hex TitleId: not answered");
  expect(!hle::parse_title_id("<TitleId>123456789</TitleId>", id), "a TitleId longer than 32 bits: not answered");
  std::printf("selftest-local-saves: %d failure(s)\n", g_fail);
  return g_fail ? 1 : 0;
}

}  // namespace gdk::app
