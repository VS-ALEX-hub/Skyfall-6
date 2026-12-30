// split_room.inl (2026-12-29), part of d3d12x.cpp behind mesh_rest.inl: a mesh call whose place the chip was to choose, and cannot, once more the old way: with room chosen by the processor. It is
// what replay_list does then (slot 129), for a call that was in line with others (split_draws.inl: mend). The rest of its groups comes at once: the draws behind it are in line already.
void mesh_call_by_room(const ConsolePipeline* pso, const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses,
                       const std::array<std::vector<uint32_t>, 64>& constants, uint64_t args, const char* refused, const D3D12_VIEWPORT* viewport, const D3D12_RECT* scissor, uint64_t submission, uint32_t list,
                       uint32_t command, uint32_t rtv_count, uint64_t dsv) {
  uint64_t total = 0;
  {
    std::lock_guard g(g_compose_lock);
    if (refused) g_mesh_space.refuse(pso->id, refused);
    const MeshCounts::Row* const row = g_mesh_counts.known(pso->id, args, GetTickCount64());
    total = row ? g_mesh_counts.joined(pso->id, g_mesh_counts.room(pso->id, *row, vkhost::present::presented())) : MeshCounts::kMostAll;
  }
  t_mesh_wish = 0, t_mesh_args = args, t_mesh_room = uint32_t(total), t_mesh_serial = 0;
  if (MeshRest::mode()) {
    MeshRest::Call& k = g_mesh_rest.keep(args, uint32_t(total), pso, constants);
    k.root = root, k.tables = tables, k.addresses = addresses, k.rtvs = t_draw_rtvs, k.rtv_count = rtv_count, k.dsv = dsv;
    k.mask = t_draw_mask, k.stencil_ref = t_draw_stencil_ref, k.cut = t_draw_cut, k.bias = t_draw_bias, k.submission = submission, k.list = list, k.command = command;
    k.has_viewport = viewport != nullptr, k.has_scissor = scissor != nullptr;
    if (viewport) k.viewport = *viewport;
    if (scissor) k.scissor = *scissor;
    t_mesh_serial = k.serial;
  }
  for (uint64_t first = 0; first < total; first += 512) {
    const uint32_t n = uint32_t(std::min<uint64_t>(512, total - first));
    mesh_space_ready(pso, n, false);
    const Command dc{12, UINT32_MAX, uint64_t(n) * lifter::gfx10::kMeshPrims * 3, 1, first, 0};
    execute_draw(12, dc, pso, root, tables, addresses, constants, rtv_count ? t_draw_rtvs[0] : 0, viewport, 4, nullptr, nullptr, 0, submission, list, command, scissor, rtv_count, dsv);
  }
  t_mesh_args = 0, t_mesh_room = 0, t_mesh_serial = 0;
  g_mesh_rest.finish(true);
}
