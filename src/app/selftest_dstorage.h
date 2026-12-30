#pragma once

namespace gdk::app {

// `gdkcompat selftest-dstorage`: exercises the xcrdapi.dll shim; returns 0 when every check passes.
int selftest_dstorage();
// `gdkcompat dstorage-bench <asks.txt> <package> [<MiB>]` (dstorage_bench.inl): the heaviest batches of a run, its parts and all of it.
int dstorage_bench(const wchar_t* asks, const wchar_t* package, double mib);

}  // namespace gdk::app
