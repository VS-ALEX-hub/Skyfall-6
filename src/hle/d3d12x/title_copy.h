#pragma once
// title_copy.h (2026-12-26): the title's own texture copies, list slots 85 and 86. Slots 16 and 17 (the desktop's CopyTextureRegion and CopyResource) never occur in a run; these two do,
// 9,261 and 6,732 times in exec346, and were not known: 85 is given a pointer to the caller's stack and three small numbers, 86 two resources and a zero, both from one place of the title.
// They are read as CopyTextureRegion and CopyResource with flags behind, and what a call says is checked against our own resource objects before anything is done (title_copy_host.inl).
#include <d3d12.h>

#include <cstdint>

namespace gdk::hle::d3d12x {
struct TitleCopySide {
  uint64_t address;            // of the resource
  D3D12_RESOURCE_DESC desc;
  uint32_t type;               // D3D12_TEXTURE_COPY_TYPE: 0 a subresource, 1 a footprint in a buffer
  uint32_t subresource;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot;
};
struct TitleCopy {
  bool whole;                  // slot 86: every subresource
  TitleCopySide dst, src;
  uint32_t x, y, z;            // where in the destination
  bool boxed;
  D3D12_BOX box;               // of the source
  uint32_t flags;
};
}  // namespace gdk::hle::d3d12x
