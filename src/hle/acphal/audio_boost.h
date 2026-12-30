#pragma once
#include <cstdint>

namespace gdk::hle::acphal {

// 2026-12-08: the title's audio threads (the thread driving XApu decoding and the thread writing the
// spatial output) are raised to THREAD_PRIORITY_HIGHEST and registered with MMCSS ("Pro Audio") the
// first time each calls in. On the console they run on reserved cores; here they compete with the
// title's ~90 other threads, and the decoder fed at ~38 % of real time (choppy, delayed sound).
// GDK_AUDIO_BOOST=0 leaves thread priorities alone. `who` names the call site for the log.
// 2026-12-30: MMCSS is for threads that work a little and often. On a busy machine it takes its threads down to the lowest priority for 2 of every 10 ms (SystemResponsiveness 20), so a thread that has more to do
// gets 79 % of a processor and no more (measured on this laptop; 98 % at TIME_CRITICAL). The title's thread that feeds XApu mixes all voices, too, and needs more than that in the running scene: in a long session
// it stood at that limit in every window with 10 to 30 % holes in the sound, and in no other. audio_boost.inl: helpers unpack for it, and when it still needs more than MMCSS gives it goes to TIME_CRITICAL by itself.
void boost_audio_thread(const char* who);
int sound_check();                    // part of selftest-park (sound_test.inl): 0, or how many things are wrong
int sound_lab(uint32_t seconds);      // gdkcompat sound-lab [seconds] (sound_lab.inl)

}  // namespace gdk::hle::acphal
