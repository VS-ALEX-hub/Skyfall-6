  {  // straight_reads_test.inl (2026-12-27), a part of selftest_park: reads of shadow maps found at run time, all of a map's under one question (straight_reads.h): the text they get, what stays, and the cube's face
    const std::string depth = "{ uint4 e = w96_1, q = uint4(0u, 0u, 0u, 0u); [branch] if ((e.y & 256u) == 0u) { float2 xy = float2(asfloat(v44), asfloat(v45)); q = asuint(of2D[e.y & 255u].SampleLevel(q2, xy, 0.0)); if ((e.y & 512u) != 0u) q = open_select(q, e.y); } v44 = q.x; }";
    const std::string test = "{ uint4 e = w100_5, q = uint4(0u, 0u, 0u, 0u); [branch] if ((e.y & 256u) == 0u) { float2 xy = float2(asfloat(v78), asfloat(v77)); float r = asfloat(v72); float w; [branch] if ((e.y & 1024u) != 0u) w = of2DArray[e.y & 255u].SampleCmpLevelZero(qc1, "
                             "float3(xy, r), asfloat(v76)); else { w = 0.0; } uint c = asuint(w); q = uint4(c, c, c, c); } v76 = q.x; }";
    const std::string depth_to = "{ const uint4 e = w96_1; float2 xy = float2(asfloat(v44), asfloat(v45)); v44 = asuint(of2D[e.y & 255u].SampleLevel(q2, xy, 0.0).x); }";
    std::string whose, two = depth;
    check(straight_read(depth, whose) == depth_to && whose == "w96_1", "straight reads: a depth");
    check(straight_read(test, whose) == "{ const uint4 e = w100_5; float2 xy = float2(asfloat(v78), asfloat(v77)); float r = asfloat(v72); v76 = asuint(of2DArray[e.y & 255u].SampleCmpLevelZero(qc1, float3(xy, r), asfloat(v76))); }" && whose == "w100_5", "straight reads: a comparison");
    two.replace(two.rfind("v44 = q.x"), 9, "v44 = q.x; v45 = q.y");
    check(straight_read(two, whose).empty() && straight_read("{ uint4 q = asuint(t2.Load(int3(uint2(v8, v5), 0u))); v1 = q.x; }", whose).empty() && straight_read("v1 = 0u;", whose).empty(), "straight reads: every other line stays");
    const std::string rest = "if (ex) {\n" + depth + "\n}\n" + test + "\n", head = "if (scc) {\nw96_1 = open_shape(open_image(s1, s2), 1u);\n", tail = "}\nv2 = v44;\n";
    std::string text = head + rest + tail, plain = "x;\nw96_1 = open_shape(open_image(s1, s2), 1u);\ny;\n";
    const StraightReads got = straighten_reads(text);
    check(got.reads == 1 && got.groups == 1 && !got.faces && text == head + "[branch] if (and((w96_1.y & 256u) == 0u, or((w96_1.y & 512u) == 0u, ((w96_1.y >> 16) & 7u) == 4u))) {\nif (ex) {\n" + depth_to + "\n}\n" + test + "\n} else {\n" + rest + "}\n" + tail,
          "straight reads: the rest of the block twice, straight and as it was; another map's reads stay");
    check(!straighten_reads(plain).reads && plain == "x;\nw96_1 = open_shape(open_image(s1, s2), 1u);\ny;\n", "straight reads: a text without them stays as it is");
    const auto old_face = [](float a, float b, float c) { const float ax = std::fabs(a), ay = std::fabs(b), az = std::fabs(c); if (az >= ax && az >= ay) return c < 0 ? 5 : 4; if (ay >= ax) return b < 0 ? 3 : 2; return a < 0 ? 1 : 0; };
    const auto new_face = [](float a, float b, float c) { const float ax = std::fabs(a), ay = std::fabs(b), az = std::fabs(c); const bool on_z = (az >= ax) & (az >= ay), on_y = ay >= ax; return on_z ? c < 0 ? 5 : 4 : on_y ? b < 0 ? 3 : 2 : a < 0 ? 1 : 0; };
    const float some[] = {0.0f, -0.0f, 1.0f, -1.0f, 0.5f, -0.5f, 2.0f, -2.0f, std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()};
    int wrong = 0;
    for (const float a : some) for (const float b : some) for (const float c : some) wrong += old_face(a, b, c) != new_face(a, b, c);
    check(!wrong, "straight reads: the face of a cube");
    const std::string names = replay::straight_names_check();
    check(names.empty(), "straight reads: the names of the texts, for a program as the game has it:" + names);
  }
