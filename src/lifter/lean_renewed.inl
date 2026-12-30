// lean_renewed.inl (2026-12-26): which compute programs get their text by the newest rules of the emitter (Layout::renewed): operand widths, kept image rows, exchanges that meet, byte dot products, one question for
// missing memory. All others keep the text they had, to the letter: the 287 programs over 14,000 instructions take the driver two hours together, and the machine has them for one evening only
// in part. kRenewAll = true: every compute program, for a compile over the night (this file is part of the stamp). Sorted. Included by gfx10_lean.inl.
constexpr bool kRenewAll = true;  // (2026-12-27) from now on
constexpr size_t kRenewUpTo = 14000;  // instructions
constexpr uint64_t kRenewed[] = {     // larger ones, by the first 16 digits of lean_code_key: the dearest of the scenes
    0x6164e16456eabb8eull,  // pso 52409, 20,174 instructions
    0x988bb5cd25e08fd7ull,  // pso 52437, 15,611
    0xf44d6936dc2c9572ull,  // pso 52437 in exec355, 14,390
};
