#pragma once
#include "program.h"

namespace ef::script {
// Code::Func keeps the original symbol in a for diagnostics and the
// resolved function in b. Code::Query uses b for the property symbol.
enum class Function : Id {
    Unknown, Pose, Random, Min, Max, Clamp, CountBits,
    Sin, Cos, Tan, Asin, Acos, Atan, Abs, Sign, Ceil, Floor, Trunc, Round,
    Frac, Sqrt, Rsqrt, Exp, Exp2, Log, Log2, Saturate
};

inline Function function_of(SV name) {
    using enum Function;
    constexpr struct {SV name; Function op;} functions[]{
        {"min",Min},{"max",Max},{"clamp",Clamp},{"countbits",CountBits},
        {"sin",Sin},{"cos",Cos},{"tan",Tan},{"asin",Asin},{"acos",Acos},{"atan",Atan},
        {"abs",Abs},{"sign",Sign},{"ceil",Ceil},{"floor",Floor},{"trunc",Trunc},
        {"round",Round},{"frac",Frac},{"sqrt",Sqrt},{"rsqrt",Rsqrt},{"exp",Exp},
        {"exp2",Exp2},{"log",Log},{"log2",Log2},{"saturate",Saturate},{"random",Random}
    };
    for (const auto &fn:functions) if (name==fn.name) return fn.op;
    return pose_field(name)?Pose:Unknown;
}

inline bool pure_function(const Expr &e) {
    const auto op=Function(e.b);
    return op!=Function::Unknown && op!=Function::Pose && op!=Function::Random;
}
} // namespace ef::script
