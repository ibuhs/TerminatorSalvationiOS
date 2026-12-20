// Terminator Salvation: game-specific host code.
//
// Every address belongs to the default.xex pinned in disc-manifest.json.

#include "terminator_pch.h"

#include <sched.h>
#include <time.h>

#include <atomic>
#include <chrono>

#include <rex/logging/log_category.h>

// The XDK Direct3D library waits for the GPU (ring buffer space, fences) in loops that call
// sub_82824478 with a wait record (+0 device, +8 last fence seen, +12 tick count at that time). It
// pauses with 32 db16cyc instructions, checks for a GPU hang, and returns 1 to keep waiting. The pause
// translates to nothing, so a waiting thread would spin a whole core. A check that says "keep waiting"
// yields during the first millisecond of a wait, so short waits end as soon as the GPU catches up, and
// sleeps 0.1 ms at a time after that. Checks of one wait follow each other at once, so a pause of more
// than 2 ms since the last one starts a new wait.
REX_EXTERN(__imp__sub_82824478);
REX_HOOK_RAW(sub_82824478) {
  using Clock = std::chrono::steady_clock;
  thread_local u32 wait_record = 0;
  thread_local Clock::time_point wait_started, last_check;
  const u32 record = ctx.r3.u32;
  __imp__sub_82824478(ctx, base);
  if (ctx.r3.u32 == 0) {
    return;
  }
  const auto now = Clock::now();
  if (record != wait_record || now - last_check > std::chrono::milliseconds(2)) {
    wait_record = record;
    wait_started = now;
  }
  if (now - wait_started < std::chrono::milliseconds(1)) {
    sched_yield();
  } else {
    const timespec pause = {0, 100000};
    nanosleep(&pause, nullptr);
  }
  last_check = Clock::now();
}

// The main thread ends each frame by waiting for the render thread's "done" flag in sub_822B3240, in a
// loop of nothing but the atomic test. This runs each time the test has just failed (midasm_hook in
// terminator_manifest.toml): short waits stay on the yield, longer ones sleep 0.1 ms per test.
void TerminatorRenderWaitPause() {
  using Clock = std::chrono::steady_clock;
  thread_local Clock::time_point wait_started, last_test;
  const auto now = Clock::now();
  if (now - last_test > std::chrono::milliseconds(1)) wait_started = now;
  if (now - wait_started < std::chrono::microseconds(200)) {
    sched_yield();
  } else {
    const timespec pause = {0, 100000};
    nanosleep(&pause, nullptr);
  }
  last_test = Clock::now();
}

// A black screen at the start: an XAudio2 engine ended while it was still mixing.
//
// The game creates an XAudio2 engine while it starts, ends it and creates another. To end one, the
// library unregisters its audio client (sub_827F2E98 with no callback), wakes the mixer's first
// thread and waits for its threads to leave. It relies on no request for sound being under way once the
// client is unregistered. ReXGlue's UnregisterClient returns while the client's callback may still run
// on its audio thread, so the wake-up could start one more pass of the mixer instead of ending it; the
// second thread then saw the request over, left, and the first waited for it for ever, with the game
// waiting for both. Unregistering now waits until the callback (sub_827F4DF8) has returned, and a
// callback that comes after that does nothing.
namespace {
std::atomic<int> g_sound_requests{0};
std::atomic<bool> g_sound_client{false};
thread_local bool t_in_sound_request = false;
}  // namespace

REX_EXTERN(__imp__sub_827F4DF8);
REX_HOOK_RAW(sub_827F4DF8) {
  ++g_sound_requests;
  t_in_sound_request = true;
  if (g_sound_client) __imp__sub_827F4DF8(ctx, base);
  t_in_sound_request = false;
  --g_sound_requests;
}

REX_EXTERN(__imp__sub_827F2E98);
REX_HOOK_RAW(sub_827F2E98) {
  g_sound_client = ctx.r4.u32 != 0;
  if (!g_sound_client && !t_in_sound_request) {
    const timespec pause = {0, 100000};
    while (g_sound_requests != 0) nanosleep(&pause, nullptr);
  }
  __imp__sub_827F2E98(ctx, base);
}

// The library keeps the mixer's three events in its own memory and builds them again with plain stores
// for each engine (sub_827EC300). ReXGlue keeps the host event it made for an address the first time
// and sees none of that: the second engine found "pass done" (0x82DF26A0) still signalled from the end
// of the first, and its first request for sound did not wait for the mixer. The host events are reset
// before the library writes them. An event whose list head is still 0 has never been used.
REX_EXTERN(__imp__KeResetEvent);
REX_EXTERN(__imp__sub_827EC300);
REX_HOOK_RAW(sub_827EC300) {
  const PPCContext saved = ctx;
  for (const u32 event : {0x82DF26B0u, 0x82DF26A0u, 0x82DF267Cu}) {
    if (REX_LOAD_U32(event + 8) != 0) {
      ctx.r3.u64 = event;
      __imp__KeResetEvent(ctx, base);
    }
  }
  ctx = saved;
  __imp__sub_827EC300(ctx, base);
}

// A crash seen once on the Mac, half a minute into the level rail_02c and not in the next run of it: an
// object was switched off (sub_82464708, r4 = 0) with the flag that says it has physics links (+352) set
// but without the list of them (+316), and the function read the list through address 0. It clears the
// flag after walking the list, so a missing list is now treated as an empty one. Why the list was
// missing is not known; the log line shows whether it happens again.
REX_EXTERN(__imp__sub_82464708);
REX_HOOK_RAW(sub_82464708) {
  const u32 unit = ctx.r3.u32;
  if ((ctx.r4.u32 & 0xFF) == 0 && REX_LOAD_U8(unit + 352) != 0 && REX_LOAD_U32(unit + 316) == 0) {
    REXLOG_WARN("Object {:08X} switched off without its list of physics links", unit);
    REX_STORE_U8(unit + 352, 0);
  }
  __imp__sub_82464708(ctx, base);
}

// Script errors. The engine calls its Lua functions with lua_call (sub_826C25F0), outside any protected
// call. An error there ends in the engine's panic handler, which throws a C++ exception, and the runtime
// has none of those: it ended the app. Seen when a test opened a checkpoint without the objective that
// the game's own saves keep with it. The outermost call is now made
// with the game's own lua_pcall, so an error is logged and only that one call is given up.
REX_EXTERN(sub_826B6EA0);  // lua_gettop(L)
REX_EXTERN(sub_826B6EB8);  // lua_settop(L, index)
REX_EXTERN(sub_826C8C50);  // lua_pcall(L, arguments, results, message handler)
REX_EXTERN(__imp__sub_826C25F0);
REX_HOOK_RAW(sub_826C25F0) {
  const u32 state = ctx.r3.u32;
  if (REX_LOAD_U32(state + 92)) {  // errorJmp: somebody further out catches errors
    __imp__sub_826C25F0(ctx, base);
    return;
  }
  const int32_t arguments = ctx.r4.s32, results = ctx.r5.s32;
  const u64 lr = ctx.lr;
  ctx.r6.u64 = 0;
  sub_826C8C50(ctx, base);
  ctx.lr = lr;
  if (ctx.r3.u32 == 0) {
    return;
  }
  // The message is the one value left in place of the function and its arguments.
  const u32 message = REX_LOAD_U32(state + 8) - 8;
  REXLOG_ERROR("Script error in a call with {} arguments: {}", arguments,
               REX_LOAD_U32(message + 4) == 4
                   ? reinterpret_cast<const char*>(REX_RAW_ADDR(REX_LOAD_U32(message) + 16))
                   : "(no text)");
  ctx.r3.u64 = state;
  sub_826B6EA0(ctx, base);
  ctx.r4.s64 = ctx.r3.s32 - 1 + (results > 0 ? results : 0);
  ctx.r3.u64 = state;
  sub_826B6EB8(ctx, base);
  ctx.lr = lr;
}

namespace terminator {
void ResetGameFixes();
}

// State kept here must not outlive a start: Xenith starts the game more than once in one process.
void terminator::ResetGameFixes() {
  g_sound_requests = 0;
  g_sound_client = false;
}
