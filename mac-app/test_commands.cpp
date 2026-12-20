// Engine commands for the macOS build only; the iOS app does not contain them.
//
// "cmd <text>" in the input script (input_script.cpp) queues a command here, which the game's main
// thread runs at the start of its next frame:
//
//   peek <hex> [words]     print guest memory; a leading * follows a pointer first
//   poke <hex> <hex>       store a word
//   hold <hex> <hex>       store a word every frame ("hold off" ends it)
//   lua <code>             run Lua in the game's own state; "return <value>" prints it
//   luafile <path>         the same with a file of the Mac
//
// Addresses belong to default.xex 0.0.0.1 (title 455607D5, media 2B7F4651).

#include "terminator_pch.h"

#include <bit>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

REX_EXTERN(sub_826B6EA0);
REX_EXTERN(sub_826B6EB8);
REX_EXTERN(sub_826C8C50);
REX_EXTERN(sub_826DC320);

namespace {
std::mutex g_lock;
std::vector<std::string> g_commands;
std::vector<std::pair<std::string, uint32_t>> g_held;

bool Readable(uint32_t address) {
  return address % 4 == 0 && ((address >= 0x40000000 && address < 0x80000000) ||
                              (address >= 0x82000000 && address < 0x82E30000) ||
                              (address >= 0xA0000000 && address < 0xFFFF0000));
}

// "82770000", "*82770000+e0" or "**82770000+18+40": each * follows one pointer, after which the
// next offset is added. Returns 0 when a pointer on the way is not one.
uint32_t Resolve(uint8_t* base, const std::string& text) {
  size_t stars = text.find_first_not_of('*');
  if (stars == std::string::npos) return 0;
  std::istringstream parts(text.substr(stars));
  std::string part;
  uint32_t at = 0;
  for (size_t i = 0; std::getline(parts, part, '+'); ++i) {
    if (i > 0 && i <= stars) {
      if (!Readable(at)) return 0;
      at = REX_LOAD_U32(at);
    }
    at += static_cast<uint32_t>(std::strtoul(part.c_str(), nullptr, 16));
  }
  return Readable(at) ? at : 0;
}

// The engine's Lua 5.1 (values of 8 bytes: the value, then the type). `state` is a lua_State: +8 is
// the stack top. The code goes onto the guest stack as a string and through luaL_loadstring and
// lua_pcall, so an error in it is printed and nothing else happens.
void RunLua(PPCContext& ctx, uint8_t* base, uint32_t state, const std::string& code) {
  const PPCContext saved = ctx;
  const uint32_t size = (static_cast<uint32_t>(code.size()) + 16) & ~15u;
  const uint32_t text = (saved.r1.u32 - size - 256) & ~15u;
  std::memcpy(REX_RAW_ADDR(text), code.c_str(), code.size() + 1);
  const auto call = [&](void (*function)(PPCContext&, uint8_t*), uint32_t a, uint32_t b = 0,
                        uint32_t c = 0, uint32_t d = 0) {
    ctx.r1.u64 = text - 512;
    ctx.r3.u64 = a;
    ctx.r4.u64 = b;
    ctx.r5.u64 = c;
    ctx.r6.u64 = d;
    function(ctx, base);
    return ctx.r3.u32;
  };
  const uint32_t top = call(sub_826B6EA0, state);      // lua_gettop
  uint32_t failed = call(sub_826DC320, state, text);   // luaL_loadstring
  if (!failed) failed = call(sub_826C8C50, state, 0, 1, 0);  // lua_pcall
  const uint32_t value = REX_LOAD_U32(state + 8) - 8;
  const uint32_t type = REX_LOAD_U32(value + 4);
  if (type == 4) {
    const uint32_t string = REX_LOAD_U32(value);
    std::fprintf(stderr, "lua%s: %s\n", failed ? " error" : "",
                 reinterpret_cast<const char*>(REX_RAW_ADDR(string + 16)));
  } else if (type == 3) {
    std::fprintf(stderr, "lua: %g\n", std::bit_cast<float>(REX_LOAD_U32(value)));
  } else {
    std::fprintf(stderr, "lua%s: type %d value %08X\n", failed ? " error" : "",
                 static_cast<int>(type), REX_LOAD_U32(value));
  }
  call(sub_826B6EB8, state, top);  // lua_settop
  ctx = saved;
}

void Run(PPCContext& ctx, uint8_t* base, const std::string& text) {
  std::istringstream words(text);
  std::string name;
  words >> name;
  // The application object of the frame function; +536 is its script state, whose first word is Lua's.
  const uint32_t state = REX_LOAD_U32(REX_LOAD_U32(ctx.r3.u32 + 536));
  if (name == "lua") {
    RunLua(ctx, base, state, text.substr(4));
  } else if (name == "luafile") {
    std::ifstream file(text.substr(8));
    RunLua(ctx, base, state, {std::istreambuf_iterator<char>(file), {}});
  } else if (name == "peek") {
    std::string where;
    uint32_t count = 16;
    words >> where >> count;
    const uint32_t at = Resolve(base, where);
    if (!at) {
      std::fprintf(stderr, "peek %s: not readable\n", where.c_str());
      return;
    }
    for (uint32_t i = 0; i < count; ++i) {
      if (i % 8 == 0) std::fprintf(stderr, "%speek %08X:", i ? "\n" : "", at + 4 * i);
      std::fprintf(stderr, " %08X", REX_LOAD_U32(at + 4 * i));
    }
    std::fprintf(stderr, "\n");
  } else if (name == "poke" || name == "hold") {
    std::string where, value;
    words >> where >> value;
    if (where == "off") {
      g_held.clear();
      return;
    }
    const uint32_t word = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 16));
    if (name == "hold") {
      g_held.emplace_back(where, word);
    } else if (const uint32_t at = Resolve(base, where)) {
      REX_STORE_U32(at, word);
    }
  }
}
}  // namespace

void RunEngineCommand(const std::string& text) {
  std::lock_guard lock(g_lock);
  g_commands.push_back(text);
}

// One pass of the main loop.
REX_EXTERN(__imp__sub_822BC660);
REX_HOOK_RAW(sub_822BC660) {
  std::vector<std::string> commands;
  {
    std::lock_guard lock(g_lock);
    commands.swap(g_commands);
  }
  for (const std::string& command : commands) Run(ctx, base, command);
  for (const auto& [where, word] : g_held) {
    if (const uint32_t at = Resolve(base, where)) REX_STORE_U32(at, word);
  }
  __imp__sub_822BC660(ctx, base);
}
