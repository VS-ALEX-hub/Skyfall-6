  {  // half_rounding_test.inl (2026-12-27), a part of selftest_park: halves are cut off where the title's FLOAT_MODE says so (half_rounding.h)
    namespace lg = lifter::gfx10;
    constexpr uint32_t kPrefetch = 0xBFA00003u, kEnd = 0xBF810000u;
    const std::vector<uint32_t> pack = {0xCC210001u, 0x0201E4FFu, 0x4788B800u, 0xF8001C0Fu, 0x00000101u};  // v_fma_mixlo_f16 v1, 70000.0, 1.0, 0; exp mrt0 v1, v1 compr done vm
    const auto program = [&](std::vector<uint32_t> front, bool packs) {
      if (packs) front.insert(front.end(), pack.begin(), pack.end());
      front.push_back(kEnd);
      return lg::build_program(front);
    };
    const lg::Program plain = program({kPrefetch}, true), own = program({kPrefetch, 0xBFA4000Cu}, true), none = program({kPrefetch, 0x7E0202F2u}, false), bare = program({}, true);
    check(plain.ok() && own.ok() && none.ok() && bare.ok() && halves_down_by_text(plain) && !halves_down_by_text(own) && !halves_down_by_text(none), "halves: programs that make halves of floats and leave the mode alone");
    check(halves_down_by_word(0x022CC343u) && !halves_down_by_word(0x022C0341u) && halves_down_by_word(0x402CC34Fu) && !halves_down_by_word(0x402C0345u), "halves: the mode in RSRC1, two pixel and two compute programs of the title");
    lg::Program down = plain, other = bare;
    const bool put = round_halves_down(down), refused = !round_halves_down(other);
    check(put && refused && down.ok() && down.instructions.size() == plain.instructions.size() && down.extent == plain.extent && std::string_view(down.instructions[0].name) == "s_round_mode" &&
          down.instructions[0].offset == 0 && down.instructions[1].offset == plain.instructions[1].offset, "halves: the mode takes the place of the first instruction, nothing moves");
    lg::Layout l;
    l.stage = lg::Stage::pixel, l.user_sgprs = 4, l.wave64 = true, l.ps_input_ena = 2;
    const auto text = [&](const lg::Program& p) { return lg::emit_lean(p, l, *lg::descriptor_plan(p, 4, true), {}, 100); };
    const lg::LeanProgram a = text(plain), b = text(down);
    check(a.error.empty() && b.error.empty() && a.hlsl.find("f2h_rtz(asfloat(") == a.hlsl.npos && b.hlsl.find("f2h_rtz(asfloat(") != b.hlsl.npos, "halves: the text cuts them off, before it rounded " + a.error + b.error);
    if (half_rounding_up_to()) {
      lg::Program c = plain, d = plain;
      c = follow_half_rounding(std::move(c), 0x402CC34Fu), d = follow_half_rounding(std::move(d), 0x402C0345u);
      check(std::string_view(c.instructions[0].name) == "s_round_mode" && std::string_view(d.instructions[0].name) == "s_inst_prefetch", "halves: a compute program follows its RSRC1");
      check(DecodedProgram(lg::Program(plain)).halves_down() && !DecodedProgram(lg::Program(own)).halves_down(), "halves: a draw's program knows it");
    }
  }
