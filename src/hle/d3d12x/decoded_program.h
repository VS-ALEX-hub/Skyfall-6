#pragma once
// (2026-12-26, memory) A program of a draw in its decoded form. That takes 85 bytes an instruction (Instruction 56 and the spare room of the list that grew, each block's list of numbers): exec350's
// 1,260 pipelines had 2.55 million, some 210 MiB, and once a pipeline's plan and forms are made hardly a draw reads them. So only the words stay, once for equal programs and in a mapped file
// (KeptBytes), and the decoded form goes when nobody has asked for it for some seconds and nobody holds it; who asks again has it made anew, 1 to 3 ms. Whoever reads one holds it: pin(), or
// `->` for one expression. It may be asked for on any thread. GDK_DRAWS_DECODED=1: they stay, as before.
#include "common/kept_bytes.h"
#include "lifter/gfx10_exec.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace gdk::hle::d3d12x {

class DecodedProgram {
 public:
  using Program = lifter::gfx10::Program;
  DecodedProgram() = default;
  explicit DecodedProgram(Program&& p);
  DecodedProgram(Program&& p, std::span<const uint32_t> words);  // `words`: what it was decoded from, as words() gives them
  explicit operator bool() const { return s_ != nullptr; }
  std::shared_ptr<const Program> pin() const;
  std::shared_ptr<const Program> operator->() const { return pin(); }
  // What is known without decoding it.
  size_t instructions() const { return s_ ? s_->instructions : 0; }
  bool writes_memory() const { return s_ && s_->writes; }
  bool halves_down() const { return s_ && s_->halves; }  // (2026-12-27) half_rounding.h: a pixel program that is started so
  std::span<const uint32_t> words() const {  // at their offsets, s_nop where nothing was decoded; then the constants it keeps behind its code
    if (!s_) return {};
    return s_->own.empty() ? std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(s_->words.data()), s_->words.size() / 4) : std::span<const uint32_t>(s_->own);
  }
  uint32_t tail() const { return s_ ? s_->tail : 0; }  // how many of those
  uint32_t tail_start() const { return s_ ? s_->tail_start : 0; }
  int32_t pc_bias() const { return s_ ? s_->pc_bias : 0; }

  static Program decode(std::span<const uint32_t> words, uint32_t tail, uint32_t tail_start, int32_t pc_bias);
  static std::vector<uint32_t> words_of(const Program& p);
  static size_t let_go(uint64_t idle_ms);  // those nobody holds and nobody has asked for since: how many
  static void start_letting_go();          // that, once a second on a thread of its own (the game; tools keep them)
  struct Tally { uint64_t programs = 0, instructions = 0, held = 0, held_instructions = 0, gone = 0, again = 0, again_us = 0, word_bytes = 0; };
  static Tally tally();

 private:
  struct State {
    std::mutex m;
    std::shared_ptr<const Program> held;  // (m)
    uint64_t used = 0;                    // (m) GetTickCount64
    KeptBytes words;
    std::vector<uint32_t> own;  // ... when there is no file for them
    uint32_t tail = 0, tail_start = 0;
    int32_t pc_bias = 0;
    size_t instructions = 0, blocks = 0, extent = 0;
    bool writes = false, halves = false;
    size_t at = 0;  // (all().m) its place there
    ~State();
  };
  struct All {
    std::mutex m;
    std::vector<State*> of;
    std::atomic<uint64_t> gone{0}, again{0}, again_us{0};
  };
  static All& all();
  std::shared_ptr<State> s_;
};

}  // namespace gdk::hle::d3d12x
