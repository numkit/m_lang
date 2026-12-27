#pragma once
// include/numkit/m_lang/m_lang.hpp
//
// Public entry points for attaching the .m language backend to a numkit::Engine,
// plus .m-specific constants/pseudo-var helpers and fusion rule registration.

#include <keel/core.h>
#include <keel/ref.h>
#include <numkit/engine/types.hpp>
#include <numkit/m_lang/fusion_rule.hpp>
#include <numkit/value/value.hpp>

namespace numkit {

class Engine;

// Reserved .m constants & pseudo-variables (relocated from L1 engine/types.hpp).
[[nodiscard]] constexpr bool isBuiltinConstant(keel::StringRef name) noexcept
{
    return name == "pi" || name == "i" || name == "j";
}

[[nodiscard]] constexpr bool isPseudoVar(keel::StringRef name) noexcept
{
    return name == "ans" || name == "nargin" || name == "nargout" || name == "end";
}

[[nodiscard]] constexpr bool isBuiltinName(keel::StringRef name) noexcept
{
    return isBuiltinConstant(name) || isPseudoVar(name);
}

Value makeMExceptionObject(keel::StringRef message,
                           keel::StringRef identifier,
                           keel::ArrayRef<CallStackFrame> stack,
                           keel::Allocator *mr);

// Compatibility entry point forwarding to m_lang::install(engine).
void installLanguageRuntime(Engine &engine);

} // namespace numkit

namespace numkit::m_lang {

/// Install the .m language backend onto `engine` (idempotent).
void install(Engine &engine);

/// Ensure the .m language backend is installed onto `engine`.
void ensureInstalled(Engine &engine);

/// Register an element-wise AST fusion rule on the .m backend.
void addFusionRule(Engine &engine, FusionRule rule);

/// Register tree-fusion match/exec callbacks on the .m backend.
void setTreeFusion(Engine &engine, TreeFusionMatchFn matchFn, TreeFusionExecFn execFn);

} // namespace numkit::m_lang
