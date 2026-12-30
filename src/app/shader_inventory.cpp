// `gdkcompat shader-inventory <out.csv> <file or directory>...`: one CSV row per shader container
// found (raw `DXBC` anywhere in a file, either console form). Files are read one at a time and
// files over 2 GiB are skipped; only hashes and statistics are written, never shader bytes.
//
// Columns: container_hash, code_hash (FNV-1a 64 of the container / of the GFX10 code: equal
// code_hash = the same program in another wrapper), victory_hash (from a VIctory capture file
// name <hash>.<stage>.cdxil), source, offset, bytes, kind, stage, threads, wave, instructions,
// decoded, refused_instructions, all_known, translates (compute 32x1x1 and emit_hlsl succeeds),
// dxc (compiles to DXIL; only tried when it translates).

#include "app/shader_inventory.h"

#include "common/blake3.h"
#include "common/inflate.h"
#include "gfx/shader_compiler.h"
#include "lifter/console_lifter.h"
#include "lifter/gfx10_exec.h"
#include "lifter/gfx10_regs.h"

#include <cstring>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <vector>

namespace gdk::app {
namespace {

uint64_t fnv(const uint8_t* p, size_t n) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (size_t k = 0; k < n; ++k) h = (h ^ p[k]) * 0x100000001b3ull;
  return h;
}

std::string csv(std::string s) {
  if (s.find_first_of(",\"\n") == std::string::npos) return s;
  std::string o = "\"";
  for (char c : s) o += c == '"' ? std::string("\"\"") : std::string(1, c);
  return o + "\"";
}

}  // namespace

int shader_inventory(const std::filesystem::path& out_path, const std::vector<std::filesystem::path>& inputs) {
  std::vector<std::filesystem::path> files;
  for (const auto& in : inputs) {
    if (std::filesystem::is_directory(in)) {
      for (const auto& e : std::filesystem::recursive_directory_iterator(in))
        if (e.is_regular_file()) files.push_back(e.path());
    } else {
      files.push_back(in);
    }
  }
  std::ofstream out(out_path, std::ios::binary);
  out << "container_hash,code_hash,victory_hash,source,offset,bytes,kind,stage,threads,wave,instructions,decoded,"
         "refused_instructions,all_known,translates,dxc,dxbc_digest,record_name,record_tag,blake3_16\n";
  size_t rows = 0, skipped = 0, records = 0, record_rejects = 0, name_ok = 0, name_bad = 0;
  std::map<std::string, size_t> per_source;
  // One container -> one CSV row (the inspection is the same for every source).
  auto row = [&](const uint8_t* c, uint32_t total, const std::string& victory, const std::string& source, size_t offset,
                 const std::string& rname, int tag) {
    const auto info = lifter::inspect_container({c, total});
    using K = lifter::ConsoleProgramInfo::Kind;
    const char* kind = info.kind == K::accc ? "ACCC" : info.kind == K::xdat ? "XDAT" : info.kind == K::console_dxil ? "DXIL-other" : "none";
    const auto& p = info.program;
    const bool console = info.kind == K::accc || info.kind == K::xdat;
    uint64_t code_hash = 0;
    size_t refused = 0;
    std::string wave, translates, dxc;
    if (console && p.ok()) {
      std::vector<uint8_t> code;
      for (const auto& ins : p.instructions)
        for (uint32_t k = 0; k < ins.dwords; ++k)
          code.insert(code.end(), reinterpret_cast<const uint8_t*>(&ins.words[k]), reinterpret_cast<const uint8_t*>(&ins.words[k]) + 4);
      code_hash = fnv(code.data(), code.size());
      for (const auto& ins : p.instructions) refused += !lifter::gfx10::unsupported_reason(ins).empty();
      const auto use = lifter::gfx10::scan_registers(p);
      wave = use.exec_ops_b64 > use.exec_ops_b32 ? "64" : use.exec_ops_b32 ? "32" : "";
      const bool shape = info.psv_stage == 5 && info.threads[0] == 32 && info.threads[1] == 1 && info.threads[2] == 1;
      const auto layout = lifter::gfx10::layout_from_rsrc(info.rsrc1, info.rsrc2);
      const auto em = refused == 0 && shape ? lifter::gfx10::emit_hlsl(p, layout) : lifter::gfx10::EmitResult{.error = "not attempted"};
      translates = em.error.empty() ? "yes" : "no";
      if (em.error.empty()) {
        try {
          const auto denorm = lifter::gfx10::dxc_args(layout);
          gfx::ShaderCompiler::instance().compile(em.hlsl, L"main", L"cs_6_6", denorm);
          dxc = "yes";
        } catch (const std::exception&) {
          dxc = "no";
        }
      }
    }
    std::string digest;  // DXBC header digest, container bytes 4..20 (the community cross-reference key)
    for (int k = 4; k < 20; ++k) digest += std::format("{:02x}", c[k]);
    out << std::format("{:016x},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}\n", fnv(c, total),
                       code_hash ? std::format("{:016x}", code_hash) : "", victory, csv(source), offset, total, kind,
                       console ? lifter::psv_stage_name(info.psv_stage) : "",
                       info.threads[0] ? std::format("{}x{}x{}", info.threads[0], info.threads[1], info.threads[2]) : "", wave,
                       console && p.ok() ? std::to_string(p.instructions.size()) : "", console ? (p.ok() ? "yes" : "no") : "",
                       console && p.ok() ? std::to_string(refused) : "", console && p.ok() ? (refused == 0 ? "yes" : "no") : "",
                       translates, dxc, digest, csv(rname), tag >= 0 ? std::to_string(tag) : "", blake3_hex16({c, total}));
    ++rows;
  };
  // Files are read in 512 MiB windows that overlap by 72 MiB (a container or record is at most
  // 64 MiB plus its header), so memory stays bounded for the 70 GB archives too; a scan resumes
  // where the previous window's last find ended, so nothing is counted twice.
  constexpr uint64_t kWindow = 512ull << 20, kOverlap = 72ull << 20;
  for (const auto& path : files) {
    const uint64_t size = std::filesystem::file_size(path);
    std::string victory;  // VIctory capture names: <16 hex>.<stage>.cdxil
    const std::string fname = path.filename().string();
    if (path.extension() == ".cdxil" && fname.size() > 17 && fname[16] == '.') victory = fname.substr(0, 16);
    if (path.extension() == ".dxil") continue;  // VIctory's translations, not console shaders
    std::ifstream f(path, std::ios::binary);
    uint64_t next_dxbc = 0, next_record = 0;  // absolute offsets the scans resume from
    for (uint64_t base = 0; base < size; base += kWindow) {
    std::vector<uint8_t> data(size_t(std::min<uint64_t>(size - base, kWindow + kOverlap)));
    f.seekg(std::streamoff(base));
    f.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size()));
    const size_t limit = base + kWindow >= size ? data.size() : size_t(kWindow);  // starts belonging to this window
    if (base == 0 && !victory.empty()) (blake3_hex16(data) == victory ? name_ok : name_bad) += 1;  // BLAKE3 cross-check
    for (size_t i = size_t(std::max<uint64_t>(next_dxbc, base) - base); i < limit && i + 32 <= data.size(); ++i) {
      if (std::memcmp(data.data() + i, "DXBC", 4) != 0) continue;
      uint32_t total, count;
      std::memcpy(&total, data.data() + i + 24, 4);
      std::memcpy(&count, data.data() + i + 28, 4);
      if (total < 32 || total > data.size() - i || count == 0 || count > 64) continue;
      row(data.data() + i, total, victory, path.string(), base + i, "", -1);
      ++per_source[path.parent_path().string()];
      i += total - 1;
      next_dxbc = base + i + 1;
    }
    // Archives: the named plaintext shader records (layout from the public RPF9 notes, see
    // docs/shader-census.md): [L][name, L-1 bytes][0][tag][csize][?][csize][usize][raw DEFLATE].
    // Only the archive index is encrypted; these records are read as stored, nothing is decrypted.
    if (path.extension() == ".rpf") {
      const size_t n = data.size();
      for (size_t i = size_t(std::max<uint64_t>(next_record, base) - base); i < limit && i + 32 < n; ++i) {
        const uint32_t len = data[i];
        if (len < 2) continue;
        const size_t p = i + len;
        if (p + 18 > n || data[p] != 0) continue;
        bool ascii = true;
        for (size_t k = i + 1; k < p && ascii; ++k) ascii = data[k] >= 0x20 && data[k] < 0x7F;
        if (!ascii) continue;
        uint32_t csize, csize2, usize;
        std::memcpy(&csize, data.data() + p + 2, 4);
        std::memcpy(&csize2, data.data() + p + 10, 4);
        std::memcpy(&usize, data.data() + p + 14, 4);
        if (csize == 0 || csize != csize2 || csize > n - (p + 18) || usize < 32 || usize > (64u << 20)) continue;
        auto payload = raw_inflate({data.data() + p + 18, csize}, usize);
        uint32_t total = 0;
        if (payload && payload->bytes.size() == usize) std::memcpy(&total, payload->bytes.data() + 24, 4);
        if (!payload || payload->bytes.size() != usize || std::memcmp(payload->bytes.data(), "DXBC", 4) != 0 || total != usize) {
          ++record_rejects;
          continue;
        }
        row(payload->bytes.data(), total, "", path.string() + " (record)", base + i,
            std::string(reinterpret_cast<const char*>(data.data() + i + 1), len - 1), data[p + 1]);
        ++records;
        ++per_source[path.string() + " (records)"];
        i = p + 18 + csize - 1;
        next_record = base + i + 1;
      }
    }
    }  // windows
  }
  std::cout << std::format("{} shader containers from {} files ({} skipped as larger than 2 GiB; {} from archive records, "
                           "{} record candidates rejected) -> {}\n",
                           rows, files.size(), skipped, records, record_rejects, out_path.string());
  if (name_ok + name_bad)
    std::cout << std::format("  BLAKE3 of capture files equals their VIctory name: {} of {}\n", name_ok, name_ok + name_bad);
  for (auto& [s, n] : per_source) std::cout << std::format("  {:6} {}\n", n, s);
  return 0;
}

}  // namespace gdk::app
