#include <std_include.hpp>

#include "func.hpp"

#include <game/impl/scr/scr.hpp>
#include <game/impl/scr/var.hpp>
#include <game/impl/sv/sv.hpp>
#include <game/utils.hpp>

#include <component/command.hpp>
#include <component/game_event.hpp>
#include <component/name.hpp>
#include <component/toast.hpp>
#include <loader/component_loader.hpp>

#include <utils/hook.hpp>
#include <utils/io.hpp>

#include <rapidjson/writer.h>

using namespace game;
using namespace game::scr;

namespace gsc {
namespace func {
namespace int64 {
// =====================================================
// Int64 builtins, string-based 64-bit arithmetic
// =====================================================

int64_t parse_int64_arg(scriptInstance_t inst, uint32_t index) {
  const char *str = Scr_GetString(inst, index);
  if (str && str[0])
    return std::strtoll(str, nullptr, 0);
  return static_cast<int64_t>(Scr_GetInt(inst, index));
}

void gscr_int64_op(scriptInstance_t inst) {
  const int64_t a = parse_int64_arg(inst, 0);
  const char *op = Scr_GetString(inst, 1);
  const int64_t b = parse_int64_arg(inst, 2);

  if (!op) {
    push_string(inst, "0");
    return;
  }

  const std::string op_str(op);
  int64_t result = 0;
  bool is_comparison = false;
  bool cmp_result = false;

  // Unsigned numbers wrap around where signed ones are undefined
  const uint64_t ua = static_cast<uint64_t>(a);
  const uint64_t ub = static_cast<uint64_t>(b);
  const bool valid_shift = b >= 0 && b < 64;

  if (op_str == "+")
    result = static_cast<int64_t>(ua + ub);
  else if (op_str == "-")
    result = static_cast<int64_t>(ua - ub);
  else if (op_str == "*")
    result = static_cast<int64_t>(ua * ub);
  else if (op_str == "/") {
    // Dividing the lowest number by -1 doesn't fit and stops the game
    result = b == 0 ? 0 : b == -1 ? static_cast<int64_t>(0 - ua) : a / b;
  } else if (op_str == "%") {
    result = (b == 0 || b == -1) ? 0 : a % b;
  } else if (op_str == "&")
    result = a & b;
  else if (op_str == "|")
    result = a | b;
  else if (op_str == "^")
    result = a ^ b;
  else if (op_str == "~")
    result = ~a;
  else if (op_str == "<<")
    result = valid_shift ? static_cast<int64_t>(ua << b) : 0;
  else if (op_str == ">>")
    result = valid_shift ? a >> b : (a < 0 ? -1 : 0);
  else if (op_str == "++")
    result = static_cast<int64_t>(ua + 1);
  else if (op_str == "--")
    result = static_cast<int64_t>(ua - 1);
  else if (op_str == ">") {
    is_comparison = true;
    cmp_result = a > b;
  } else if (op_str == ">=") {
    is_comparison = true;
    cmp_result = a >= b;
  } else if (op_str == "<") {
    is_comparison = true;
    cmp_result = a < b;
  } else if (op_str == "<=") {
    is_comparison = true;
    cmp_result = a <= b;
  } else if (op_str == "==") {
    is_comparison = true;
    cmp_result = a == b;
  } else if (op_str == "!=") {
    is_comparison = true;
    cmp_result = a != b;
  } else {
    push_string(inst, "0");
    return;
  }

  if (is_comparison)
    push(inst, cmp_result);
  else
    push_string(inst, std::to_string(result).c_str());
}

void gscr_int64_isint(scriptInstance_t inst) {
  const int64_t val = parse_int64_arg(inst, 0);
  push(inst, (val >= INT32_MIN && val <= INT32_MAX));
}

void gscr_int64_toint(scriptInstance_t inst) {
  const int64_t val = parse_int64_arg(inst, 0);
  push(inst, static_cast<int>(val));
}

void gscr_int64_min(scriptInstance_t inst) {
  const int64_t a = parse_int64_arg(inst, 0);
  const int64_t b = parse_int64_arg(inst, 1);
  push_string(inst, std::to_string(std::min(a, b)).c_str());
}

void gscr_int64_max(scriptInstance_t inst) {
  const int64_t a = parse_int64_arg(inst, 0);
  const int64_t b = parse_int64_arg(inst, 1);
  push_string(inst, std::to_string(std::max(a, b)).c_str());
}

void gscr_int64_abs(scriptInstance_t inst) {
  const int64_t a = parse_int64_arg(inst, 0);
  // The lowest number has no positive counterpart and stays as it is
  const int64_t result =
      a < 0 ? static_cast<int64_t>(0 - static_cast<uint64_t>(a)) : a;
  push_string(inst, std::to_string(result).c_str());
}

void gscr_int64_clamp(scriptInstance_t inst) {
  const int64_t val = parse_int64_arg(inst, 0);
  const int64_t lo = parse_int64_arg(inst, 1);
  const int64_t hi = parse_int64_arg(inst, 2);
  push_string(inst, std::to_string(std::clamp(val, lo, hi)).c_str());
}

void gscr_int64_tostring(scriptInstance_t inst) {
  const int64_t val = parse_int64_arg(inst, 0);
  push_string(inst, std::to_string(val).c_str());
}

struct component final : generic_component {
  DEFINE_COMPONENT_NAME("gsc/func/int64");

  void post_unpack() override {

    // int64 arithmetic, related utils
    register_builtin("int64_op", gscr_int64_op, 3);
    register_builtin("int64_isint", gscr_int64_isint, 1);
    register_builtin("int64_toint", gscr_int64_toint, 1);
    register_builtin("int64_min", gscr_int64_min, 2);
    register_builtin("int64_max", gscr_int64_max, 2);
    register_builtin("int64_abs", gscr_int64_abs, 1);
    register_builtin("int64_clamp", gscr_int64_clamp, 3);
    register_builtin("int64_tostring", gscr_int64_tostring, 1);
  }
};
} // namespace int64
} // namespace func
} // namespace gsc

REGISTER_COMPONENT(gsc::func::int64::component)
