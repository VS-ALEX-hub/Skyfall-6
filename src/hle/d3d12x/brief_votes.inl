// (2026-12-26, speed) Compute programs that get the shorter exchange between the host subgroups of a wave (Layout::brief_votes, LeanEmitter::wave_helpers): the dear ones that have
// many of them. The values are the same for every program; it is a list only so that the others need not be compiled again. Sorted. Included by lean_exec.inl.
constexpr uint64_t kBriefVotes[] = {
    0x23f31b2c0285a52eull,  // pso 52604: 0.147 -> 0.10 to 0.13 ms
    0x23f814e72fad88d4ull,  // pso 52370: not measured; 64 ms a picture in the cell, 148 exchanges
    0x28de0e3dd71faaffull,  // pso 53110: 13.21 -> 8.63 ms with eight shadowed lamps a tile
    0x2e881d41c2057895ull,  // pso 53004: not measured
    0x30a0798062d52d3bull,  // pso 52436: not measured; 18 ms a picture in the cell
    0x50347180dacb7d5eull,  // pso 52452: not measured; 11 ms a picture in the cell
    0x9671db26caaca8b3ull,  // pso 52940: not measured; 17 ms a picture in the cell
    0xaf5c80366bdbfe97ull,  // pso 54104: 5.38 -> 3.72 ms
    0xb03241d4e967b890ull,  // pso 53982: not measured; 33 ms a picture in the cell
    0xbccf6b096bf44a0full,  // pso 53006: 0.265 -> 0.230 ms
    0xc6dd5bbd2b2ed5a0ull,  // pso 53109: not measured
};
