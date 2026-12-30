#pragma once

namespace gdk::app {

// `gdkcompat selftest-xg`: exercises the xg_xs.dll shim; returns 0 when every check passes.
int selftest_xg();

}  // namespace gdk::app
