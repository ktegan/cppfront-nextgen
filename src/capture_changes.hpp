#pragma once

#include <cppfront_nextgen/ir.hpp>

#include <set>

#include "known_types.hpp"

namespace cppfront_nextgen {

// The function expressions with captures whose bodies change none of them,
// so that their lambdas' call operators need not be `mutable`.
[[nodiscard]] auto unchanged_capture_lambdas(const ir_program& program, const known_types& types)
    -> std::set<symbol_id>;

}
