// (2026-12-26, speed) Compute programs whose loops through the ray-tracing trees go without exchanges between the host subgroups (Layout::own_walks, LeanEmitter::find_walks): every thread
// follows its own ray. The emitter proves what it uses: that shared memory is nothing but places of the threads' own (own_places), that what a lane leaves behind in its masks when it goes
// early is never looked at (left_over), that a mask kept as a number is only asked for the lane's own bit (own_bit_only). Where it cannot, the exchange stays; so a program in this list that
// does not fit only takes longer to translate. NOT here, because their threads hand each other work through shared memory and nothing is gained: 2317a71c7f34c2d6 (52942), 8d51e4deaae1cdbd
// (52943), 9671db26caaca8b3 (52940), 9b380db9dbe0869e, bbdc073fc8e1a62b, d7c94525400f1579. Sorted. Included by lean_exec.inl. The numbers: exchanges in the text, before -> after.
constexpr uint64_t kOwnWalks[] = {
    0x23f814e72fad88d4ull,  // pso 52370: 172 -> 19. 25.4 -> 13.8 ms with the first form of this (3,175 groups, 8 lanes, a stand-in cell block; every stored value the same), 18.9 -> 11.9 outdoors
    0x30a0798062d52d3bull,  // pso 52436: 360 -> 170 (four of its eight loops free)
    0x48b3f3aca39e800bull,  // pso 52460: 185 -> 65, all four loops free
    0x50347180dacb7d5eull,  // pso 52452: 37 -> 5, both loops free
    0x6164e16456eabb8eull,  // pso 52409: 794 -> 545; it has no such loop, only the finer rule for branches
    0xb03241d4e967b890ull,  // pso 53982: 496 -> 330, one of seven loops free
    0xd122c5e0df6cc0cbull,  // pso 52402: 368 -> 180, as 52436
    0xdf4755cd6e466708ull,  // 57 -> 12
};
