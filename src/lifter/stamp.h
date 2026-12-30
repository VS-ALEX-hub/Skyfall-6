#pragma once
namespace gdk::lifter {
// The hash of the translator's sources (tools/cmake/lifter_stamp.cmake): the same stamp, the same HLSL for the same program and layout.
const char* translator_stamp();
const char* lean_stamp();  // the same with the lean form's sources (*.inl)
}  // namespace gdk::lifter
