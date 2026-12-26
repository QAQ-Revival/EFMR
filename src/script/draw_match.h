#pragma once
#include "scripts.h"

namespace ef::script {
struct DrawTest {
    enum Comparison : uint8_t {Any,Equal,NotEqual,Less,LessEqual,Greater,GreaterEqual};
    Comparison op=Any;
    u32 value{};
    bool operator==(const DrawTest &) const=default;
    bool parse(std::string_view text,bool signedField);
    template<class T> bool matches(T actual) const {
        const T rhs=static_cast<T>(value);
        switch (op) {
        case Any:return true;
        case Equal:return actual==rhs;
        case NotEqual:return actual!=rhs;
        case Less:return actual<rhs;
        case LessEqual:return actual<=rhs;
        case Greater:return actual>rhs;
        case GreaterEqual:return actual>=rhs;
        }
        return false;
    }
};

struct DrawRange {
    DrawTest indices,first,base,instances,start,vertices;
    bool scaledOnly{};
    bool operator==(const DrawRange &) const=default;
    DrawTest *field(std::string_view key);
    bool matches(const DrawArgs &draw,bool scaled=true) const {
        return (!scaledOnly || scaled) && indices.matches(draw.count) &&
               first.matches(draw.first) && base.matches(draw.base) &&
               instances.matches(draw.instances) && start.matches(draw.start) && vertices.matches(draw.vertices);
    }
};

struct ImageRange {
    bool required{};
    DrawTest width,height,mips;
    bool matches(const Data *image) const {
        if (!required) return true;
        if (!image || !image->image) return false;
        auto test=[](const DrawTest &rule,u32 actual) {
            return rule.op==DrawTest::Any || (actual && rule.matches(actual));
        };
        return test(width,image->width) && test(height,image->height) && test(mips,image->mips);
    }
};
} // namespace ef::script
