#pragma once
// include/numkit/m_lang/lang.hpp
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
} // namespace numkit

namespace numkit::m_lang {

// Reserved .m constants & pseudo-variables.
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

/// Install the .m language backend onto `engine` (idempotent).
void install(Engine &engine);

/// Ensure the .m language backend is installed onto `engine`.
void ensureInstalled(Engine &engine);

/// Install the .m language backend and all core .m language builtins onto `engine`.
void installLanguageRuntime(Engine &engine);

/// Register a VM block-level elementwise fusion rule on the .m runtime attached to `engine`.
void addFusionRule(Engine &engine, FusionRule rule);

/// Configure the tree-level AST fusion matcher and executor on `engine`'s .m runtime.
void setTreeFusion(Engine &engine, TreeFusionMatchFn matchFn, TreeFusionExecFn execFn);

/// Pump any running `timer` instances whose deadline has elapsed on `engine`.
/// Returns `true` if at least one timer callback executed.
bool pumpDueTimers(Engine &engine);

/// Return `true` if `engine` currently has at least one valid `timer` with `Running == 'on'`.
[[nodiscard]] bool hasRunningTimers(const Engine &engine) noexcept;

} // namespace numkit::m_lang
