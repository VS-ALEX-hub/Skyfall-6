// (2026-12-24, speed) The lane width at which a compute program ran fastest on this chip, where the driver's own choice was at least 5% slower in two measurements of captured
// dispatches (GDK_LAB_WIDTHS=1,8,16,32, medians of 15). No rule by size did better than the driver as a whole; measured one by one these take a fifth off. Sorted by key. Included by lean_exec.inl.
struct LaneWidth { uint64_t program; uint8_t lanes; };
constexpr LaneWidth kLaneWidths[] = {
    {0x00396a72f6bc9949ull, 16},  // pso 52274, 511 instructions: 0.030 -> 0.024 ms
    {0x05833eaf993a8041ull, 16},  // pso 54524, 599 instructions: 0.350 -> 0.319 ms
    {0x06e7f53c69ddc2f5ull, 16},  // pso 53197, 557 instructions: 0.762 -> 0.703 ms
    {0x0976ae06a8aa5381ull, 32},  // pso 52402, 145 instructions: 0.011 -> 0.009 ms
    {0x0a50052e1b6c852cull, 8},  // pso 52601, 1737 instructions: 0.075 (16, the driver's) -> 0.060 ms; again 0.079 -> 0.063 (2026-12-27)
    {0x0b1f7fdb494cf625ull, 8},  // pso 53238, 534 instructions: 0.010 -> 0.009 ms
    {0x0dccf6dd34ac3d3full, 8},  // pso 54111, 53 instructions: 0.014 -> 0.012 ms
    {0x0dea472d15061123ull, 8},  // pso 52474, 3255 instructions: 0.016 -> 0.014 ms
    {0x17178319c0892e4aull, 8},  // pso 52449, 15534 instructions: 0.011 -> 0.009 ms
    {0x17912c5250787909ull, 16},  // pso 51971, 1368 instructions: 0.017 -> 0.014 ms
    {0x18c2fc4025592df3ull, 8},  // pso 53285, 2537 instructions: 0.195 -> 0.180 ms
    {0x1b572a79c8e25348ull, 16},  // pso 53240, 646 instructions: 0.011 -> 0.009 ms
    {0x1d28dd70a0dac3fdull, 32},  // pso 52164, 268 instructions: 0.152 -> 0.134 ms
    {0x1e1b40e0b265ac67ull, 8},  // pso 52111, 205 instructions: 0.027 -> 0.017 ms
    {0x1e849901b9b5941aull, 16},  // pso 52479, 4023 instructions: with work to do 1.27 ms at 32, 0.97 at 16; again 1.20 and 0.90 (2026-12-27)
    {0x1ea2eda164632e44ull, 8},  // pso 53241, 534 instructions: 0.010 -> 0.009 ms
    {0x2317a71c7f34c2d6ull, 8},  // pso 52942, 3618 instructions: 0.051 -> 0.038 ms
    {0x23f31b2c0285a52eull, 8},  // pso 52604, 3401 instructions: 0.076 -> 0.066 ms
    {0x23f814e72fad88d4ull, 8},  // pso 52370, 3899 instructions: 43.9 -> 27.0 ms (the dearest ray program, 3,175 groups in a stand-in cell block; 2026-12-26)
    {0x25c1bada20d38aa7ull, 32},  // pso 51903, 237 instructions: 0.160 -> 0.146 ms
    {0x261d3fa3fba75c2aull, 16},  // pso 54520, 2500 instructions: 4.721 -> 3.543 ms
    {0x281758cebd8bdc0dull, 8},  // pso 52904, 934 instructions: 0.061 -> 0.045 ms
    {0x28de0e3dd71faaffull, 16},  // pso 53110, 4913 instructions: 11.779 -> 7.784 ms
    {0x2b234b9c6116f181ull, 16},  // pso 54062, 820 instructions: 0.400 -> 0.357 ms
    {0x2e881d41c2057895ull, 8},  // pso 53004, 2343 instructions: 0.639 -> 0.537 ms
    {0x2fd94ae0bbc3eab4ull, 8},  // pso 53236, 1015 instructions: 0.013 -> 0.012 ms
    {0x30a0798062d52d3bull, 8},  // pso 52436: not measured (2026-12-26); spills 15,840 bytes of registers at 16 lanes, 1,088 at 8, as pso 52370 did
    {0x33445438d737165full, 8},  // pso 53040, 1097 instructions: 0.040 -> 0.032 ms
    {0x340779199f20949aull, 16},  // pso 53219, 426 instructions: on exec357's input (616 groups) 0.630 ms at 8 lanes, 0.542 at 16, 3.5 at 32 (the 8 of before came from an input with nothing to do)
    {0x34ec70d6b5cc8632ull, 16},  // pso 52381, 2999 instructions: 0.030 -> 0.026 ms
    {0x3ea520608fa6912full, 16},  // pso 53237, 502 instructions: 0.011 -> 0.010 ms
    {0x42989606609f16a5ull, 8},  // pso 53269, 2458 instructions: 0.222 -> 0.210 ms
    {0x4a07f0e80ffa2847ull, 8},  // pso 53034, 1657 instructions: 0.724 -> 0.651 ms
    {0x4dac50606b083e0bull, 16},  // pso 53033, 232 instructions: 0.854 -> 0.641 ms
    {0x4f05907dc6cbb573ull, 16},  // pso 52005, 433 instructions: 1.551 -> 1.240 ms
    {0x4fcd1b84cbe32e3bull, 8},  // pso 53037, 1829 instructions: 0.168 -> 0.143 ms
    {0x50347180dacb7d5eull, 8},  // pso 52452: not measured; spills 3,360 bytes at 16 lanes, none at 8
    {0x50b2f2b949a37f32ull, 32},  // pso 52537, 159 instructions: 0.560 -> 0.469 ms
    {0x586c8bbdce26aad2ull, 16},  // pso 51898, 436 instructions: 0.732 -> 0.603 ms
    {0x5cb79fe12dc9f9a5ull, 8},  // pso 52596, 1073 instructions: 0.078 ms at 16, 0.072 at 8; again 0.077 and 0.071 (2026-12-27)
    {0x5f7c4471b1cdc0e2ull, 8},  // pso 52983, 6596 instructions: 1.014 -> 0.796 ms
    {0x651d0ae538c40de5ull, 32},  // pso 54055, 395 instructions: 0.844 -> 0.668 ms
    {0x660a87164979604eull, 8},  // pso 52599, 1544 instructions: 0.115 -> 0.096 ms
    {0x682f3aca11806bb9ull, 16},  // pso 53327, 454 instructions: 0.017 -> 0.014 ms
    {0x692048984ba0eb49ull, 32},  // pso 54236, 136 instructions: 0.432 -> 0.308 ms
    {0x69a097db0cb1fedeull, 32},  // pso 51947, 872 instructions: 3.219 -> 2.289 ms (exec357)
    {0x7a784d90aa8cfd01ull, 16},  // pso 52383, 1266 instructions: 0.188 -> 0.161 ms
    {0x7bc2d6f819c36a06ull, 16},  // pso 53199, 514 instructions: 0.070 -> 0.064 ms
    {0x83bdef01e4b04881ull, 8},  // pso 52473, 7238 instructions: 0.018 -> 0.015 ms
    {0x83f75b379c920b29ull, 16},  // pso 52209, 747 instructions: 0.029 -> 0.027 ms
    {0x86a0442d4bdaebf7ull, 16},  // pso 52105, 1548 instructions: with the chip's 16-bit floats 0.171 ms at 8, 0.162 at 16; again 0.170 and 0.161 (2026-12-27)
    {0x8aaff5fc32f2de3dull, 16},  // pso 52463, 850 instructions: 1.089 -> 1.002 ms
    {0x8b99f4e7305f1570ull, 32},  // pso 53031, 435 instructions: 0.737 -> 0.554 ms
    {0x8d364378a2acbaedull, 32},  // pso 52201, 490 instructions: 0.766 -> 0.564 ms
    {0x8e14ff163c7f8a5aull, 8},  // pso 52611, 795 instructions: 0.046 -> 0.037 ms
    {0x8e75c6bdf92e8130ull, 8},  // pso 53098, 50 instructions: 0.265 -> 0.219 ms
    {0x917d64b8ce563477ull, 16},  // pso 52431, 181 instructions, with the narrow stores: 0.898 ms, 1.255 at 8 lanes, 1.349 at 32, which is what the driver takes (exec357)
    {0x9671db26caaca8b3ull, 8},  // pso 52940, 4144 instructions: 0.334 -> 0.252 ms
    {0x96fddf3cbc459de1ull, 8},  // pso 52408, 665 instructions: 0.038 -> 0.034 ms
    {0x9aa66f5de74e2d44ull, 8},  // pso 52175, 1953 instructions: 0.651 -> 0.525 ms
    {0x9d63d43d6a486e50ull, 8},  // pso 51978, 1967 instructions: on exec357's input (46 groups) 0.202 ms at 8 lanes, 0.229 at 16, 0.457 at 32 (the 32 of before came from an input with nothing to do)
    {0x9dcd4f0e63e5825dull, 16},  // pso 54105, 1657 instructions: 1.663 -> 1.123 ms
    {0x9fe4cbd12ae20447ull, 16},  // pso 52467, 6171 instructions: with work to do 0.62 ms at 32, 0.28 at 16; again 0.57 and 0.26 (2026-12-27)
    {0xa1bd3648e67b2e54ull, 32},  // pso 52358, 734 instructions: 0.102 -> 0.078 ms
    {0xa52f3bb0cbc39674ull, 16},  // pso 54003, 1282 instructions: 0.039 -> 0.031 ms
    {0xab31bad4207f6a6bull, 8},  // pso 53289, 2021 instructions: 0.180 -> 0.169 ms
    {0xab74bfc1d2551a89ull, 8},  // pso 53245, 2603 instructions: 0.260 -> 0.243 ms
    {0xab9a80b1759da882ull, 16},  // pso 54109, 357 instructions: 0.086 -> 0.072 ms
    {0xaf5c80366bdbfe97ull, 16},  // pso 54104, 2581 instructions: 5.325 -> 4.448 ms
    {0xb03241d4e967b890ull, 8},  // pso 53982: not measured (2026-12-26); left to itself the driver ends at 8 lanes too, with 152,907 instructions; asked for 8 an older text had 126,604
    {0xb2300e1ba72710eaull, 8},  // pso 53061, 1445 instructions: 0.738 -> 0.530 ms
    {0xb31e248f7e022769ull, 16},  // pso 51980, 2534 instructions: 0.019 -> 0.017 ms
    {0xb56308631220ec1eull, 32},  // pso 51899, 69 instructions: 0.340 -> 0.267 ms
    {0xb8c26a3ad05778a9ull, 8},  // pso 51952, 299 instructions: 0.019 -> 0.018 ms
    {0xbddcbf77fc906129ull, 8},  // pso 53062, 1539 instructions: 0.860 -> 0.777 ms
    {0xc04cd05ca6a86985ull, 16},  // pso 52153, 1263 instructions: 1.155 -> 1.027 ms
    {0xc2ca9f684e1ef05dull, 16},  // pso 52362, 4462 instructions: 1.885 -> 0.922 ms
    {0xc2f5ebcc0f3233b4ull, 32},  // pso 52099, 46 instructions: 0.011 -> 0.010 ms
    {0xc31423e4fc360aa4ull, 8},  // pso 53200, 586 instructions: 0.405 -> 0.347 ms
    {0xc3ca7b86f895c510ull, 16},  // pso 54113, 1451 instructions: 0.066 -> 0.044 ms
    {0xc50a6e44627d9754ull, 8},  // pso 52516, 1074 instructions: 0.019 -> 0.018 ms
    {0xc6dd5bbd2b2ed5a0ull, 16},  // pso 53109, 4478 instructions: 0.429 -> 0.194 ms
    {0xc891ece8d16daa20ull, 8},  // pso 52903, 1760 instructions: 0.096 -> 0.071 ms
    {0xc8a4ba19399c205dull, 16},  // pso 52319, 2499 instructions: 0.264 -> 0.224 ms
    {0xc944a2a4d191be75ull, 16},  // pso 52469, 3812 instructions: 0.011 -> 0.010 ms
    {0xca0115cee04d6254ull, 32},  // pso 54516, 568 instructions: 0.477 -> 0.332 ms
    {0xcbc3ba08fd5cde40ull, 8},  // pso 52024, 7054 instructions: 1.054 -> 0.615 ms
    {0xcd580917008e920cull, 16},  // pso 54521, 2500 instructions: 3.322 -> 2.487 ms
    {0xcdf4891a1f3df1bfull, 8},  // pso 52355, 1800 instructions: 0.170 -> 0.146 ms
    {0xd122c5e0df6cc0cbull, 8},  // pso 52402: not measured; spills 15,552 bytes at 16 lanes, 1,056 at 8
    {0xdb4d652a36252923ull, 8},  // pso 52404, 244 instructions: 1.382 -> 0.932 ms
    {0xdbc451140fb30562ull, 8},  // pso 52330, 102 instructions: 0.010 -> 0.009 ms
    {0xdbfa8831a2e9fe58ull, 16},  // pso 52008, 1727 instructions: 1.770 -> 1.160 ms
    {0xde693418da7ce342ull, 16},  // pso 52415, 1027 instructions: 0.061 -> 0.048 ms
    {0xdef348b3b52b3754ull, 16},  // pso 52327, 3139 instructions: 0.221 -> 0.085 ms
    {0xdfe44195332f1b51ull, 16},  // pso 52017, 282 instructions: 0.044 -> 0.040 ms
    {0xe14c681839561123ull, 8},  // pso 54512, 1529 instructions: 0.749 -> 0.710 ms
    {0xe1b5b79234dd3ae0ull, 16},  // pso 52015, 127 instructions: 0.220 -> 0.128 ms
    {0xe6f6852e01dcfb0eull, 32},  // pso 52393, 194 instructions: 0.282 -> 0.243 ms
    {0xea8775458f061912ull, 8},  // pso 52210, 316 instructions: 0.594 -> 0.486 ms
    {0xeacc94090c910fdbull, 16},  // pso 53026, 229 instructions: 0.093 -> 0.086 ms
    {0xec066f5d38da2c41ull, 8},  // pso 53246, 2944 instructions: 0.118 -> 0.112 ms
    {0xec9767bd00087659ull, 16},  // pso 52188, 90 instructions: 0.065 -> 0.053 ms
    {0xef56802ce88a0665ull, 32},  // pso 51999, 96 instructions: 0.416 -> 0.377 ms
    {0xf4828dc7dd3da0a0ull, 16},  // pso 52107, 934 instructions: with the chip's 16-bit floats 0.116 ms at 8, 0.103 at 16; again 0.110 and 0.099 (2026-12-27)
    {0xfa7b12c75c1cd71dull, 16},  // pso 52113, 225 instructions: 0.051 -> 0.026 ms
    {0xfcdd6c36d7cc7bf3ull, 8},  // pso 53392, 20885 instructions: not measured. At its own choice the driver's compiler crashed (0xc0000005 after 303 s), so this light program never ran
    {0xfed8aa228666e3f3ull, 32},  // pso 51902, 237 instructions: 0.162 -> 0.140 ms
};
