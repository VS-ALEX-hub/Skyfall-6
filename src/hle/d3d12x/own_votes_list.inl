// own_votes_list.inl (2026-12-29; own_votes.h): the programs whose threads answer the votes for themselves, with the places the rule finds in each: votes, joint, masks, firsts, levels, stops, kept; then the lanes.
inline constexpr OwnVotesOne kOwnVotes[] = {
    {"23f31b2c0285a52e", 3401, {32, 0, 22, 0, 0, 7, 0}, 8},  // pso 52604: 0.200 -> 0.136 ms (exec357)
    {"4f05907dc6cbb573", 433, {3, 0, 0, 10, 0, 0, 6}, 16},  // pso 52005: 2.65 -> 1.05 ms (exec357), three votes are values and stay
    {"4fcd1b84cbe32e3b", 1829, {12, 0, 0, 0, 0, 0, 2}, 8},  // pso 53037: 2.92 -> 1.85 ms (exec380)
    {"577e9431cdf94d34", 1465, {8, 0, 0, 2, 0, 0, 2}, 16},  // pso 53217: 1.50 -> 1.08 ms (exec357)
    {"776018996b99a518", 499, {11, 0, 0, 0, 15, 0, 1}, 0},  // pso 53068: 3.66 -> 1.09 ms (exec357)
    {"9dcd4f0e63e5825d", 1657, {29, 0, 7, 0, 0, 3, 50}, 16},  // pso 54105: 2.69 -> 1.27 ms (exec357)
    {"a471879665b93129", 1948, {14, 0, 10, 0, 0, 0, 4}, 16},  // pso 53228: 1.79 -> 1.04 ms (exec380)
    {"aa88e06a5c03ad88", 3084, {22, 0, 0, 0, 0, 0, 0}, 8},  // pso 52605: 0.212 -> 0.151 ms (exec357)
    {"af5c80366bdbfe97", 2581, {47, 0, 16, 0, 0, 2, 5}, 16},  // pso 54104: 7.88 -> 3.09 ms (exec357), one vote is a value and stays
    // (2026-12-29) the wind: made-up inputs only, 6 seeds, 157 of its 163 blocks walked, the same bits; with 1,024 groups 530 -> 174 ms of made-up work. Without `rounds`: its four loops end by a count that is the same for all
    // threads in them, and with it no vote could go; what its blocks leave in scalars is read behind them only as a mask's own bit `&& ex` (review: scal.py, loops.py)
    {"261d3fa3fba75c2a", 2500, {64, 0, 55, 0, 0, 27, 0}, 16},  // pso 54520
    // the ways out of its loops stay votes from here on (rounds); 52175: made-up inputs, 6 seeds, 285 -> 175 ms
    {"9aa66f5de74e2d44", 1953, {43, 0, 5, 0, 0, 1, 10}, 8, true},  // pso 52175
    // the fog, second march: exec380, what they write the same bits as translated (52997, 53006, 53009: 20 to 265 of 130,560 numbers off by 4e-6 at most, five by one step of their format; and a volume of 80x46x68 whose columns are written by whichever of nine places with the same depth comes last, so that it differs from itself with either text, in 7 to 22,874 of its numbers, and between the two in 311 to 24,505)
    {"a343175aa2121d10", 2000, {12, 0, 1, 0, 0, 0, 5}, 8, true},  // pso 52995: 2.29 -> 2.10 ms
    {"2ca4915945cc7836", 2331, {15, 0, 4, 0, 0, 1, 13}, 8, true},  // pso 52996: 0.93 -> 0.82 ms
    {"5f7ed030ef69f6ef", 2808, {22, 0, 1, 0, 0, 1, 8}, 8, true},  // pso 52997: 8.94 -> 7.44 ms
    {"ae1fbf8104f1312b", 3138, {26, 0, 2, 0, 0, 0, 11}, 8, true},  // pso 52998: 3.48 -> 2.67 ms
    {"bccf6b096bf44a0f", 3168, {26, 0, 2, 0, 0, 0, 11}, 8, true},  // pso 53006: 20.9 -> 15.7 ms
    {"f9afa87aedefe644", 2157, {13, 0, 1, 0, 0, 0, 5}, 8, true},  // pso 53007: 2.95 -> 2.37 ms
    {"4dd15089ffbd3a40", 2953, {22, 0, 2, 0, 0, 0, 13}, 8, true},  // pso 53009: 29.3 -> 27.0 ms
    // ... and two of the same family without a recording: made-up inputs, 4 seeds, the same bits
    {"3e656142a711d1e8", 2034, {12, 0, 1, 0, 0, 0, 5}, 8, true},  // pso 53003
    {"63a3dd2c176abf3f", 2839, {17, 0, 2, 0, 0, 1, 13}, 8, true},  // pso 53005
    {"bddcbf77fc906129", 1539, {15, 0, 3, 0, 0, 1, 3}, 8},  // pso 53062: 1.32 -> 0.92 ms (exec380)
};
