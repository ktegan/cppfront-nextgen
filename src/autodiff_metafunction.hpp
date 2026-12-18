#pragma once

#include <string>
#include <vector>

#include <cppfront_nextgen/diagnostic.hpp>
#include <cppfront_nextgen/experiments.hpp>
#include <cppfront_nextgen/ir.hpp>

namespace cppfront_nextgen {

// `@autodiff`: for each use of the metaclass, in program order, generates the
// derivative of each function of the type, and of the functions and types those
// functions use, as upstream's reflect.h2 does. The derivatives are Cpp2 text
// parsed into ordinary IR members, so reflection and lowering treat them like
// user declarations, parsed with the program's `experiments`.
auto apply_autodiff(ir_program& program, const experiment_set& experiments,
                    std::vector<diagnostic>& diagnostics) -> void;

// The runtime support headers, such as `"cpp2taylor.h"`, that the `@autodiff`
// uses in `declarations` need.
[[nodiscard]] auto autodiff_includes(const std::vector<ir_declaration>& declarations)
    -> std::vector<std::string>;

}
