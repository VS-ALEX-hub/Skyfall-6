#pragma once
// (2026-12-23) Offline timing of captured compute dispatches (compute_lab.cpp).
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace gdk::hle::d3d12x::replay {
int compute_lab_main(const std::filesystem::path& dir, const std::string& which, int rounds);
int tree_lab_main(const std::filesystem::path& dir, const std::filesystem::path& module, int rounds);
// replay.cpp, for the lab: the latest measured GPU milliseconds of a pipeline's dispatch (< 0: none), and why the last dispatch did not run
double lab_gpu_ms(uint32_t pso);
void lab_width(uint32_t pso, uint32_t width);  // lane width of its pipelines from here on (0: what the program asks for, 1: the driver's choice)
std::string lab_stats(uint32_t pso);
std::string lab_last_refusal();
void lab_set_lean(int mode);  // as GDK_LEAN: 0 off, 2 only; -1: what GDK_LEAN says
void lab_set_memory(std::vector<std::pair<uint64_t, uint64_t>> ranges);  // (2026-12-26) address, bytes: what was recorded for the next dispatches, for the old form's windows
std::vector<uint32_t> lab_asked(uint32_t pso);  // the 2 MiB pieces of title memory (address >> 21) its fast form asked for
std::vector<std::pair<uint64_t, uint64_t>> lab_written();  // what the dispatches of the open batch write
}  // namespace gdk::hle::d3d12x::replay
