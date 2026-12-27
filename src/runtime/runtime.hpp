#pragma once
// src/runtime/runtime.hpp
//
// Self-contained .m language runtime state owned by LangBackend.
// Zero pollution of L1 EngineImpl, FunctionRegistry, or SessionContext.

#include <keel/array.h>
#include <keel/core.h>
#include <keel/hash_map.h>
#include <keel/memory.h>
#include <keel/optional.h>
#include <keel/smart_ptr.h>
#include <keel/string.h>
#include <numkit/engine/engine.hpp>
#include <numkit/engine/spi/engine_impl.hpp>
#include <numkit/engine/spi/session_context.hpp>
#include <numkit/m_lang/fusion_rule.hpp>
#include <numkit/m_lang/lang.hpp>
#include <numkit/sys/host_hooks.hpp>

namespace numkit {
struct DebugFrameBinding;
class IDebugSessionBackend;
} // namespace numkit

namespace numkit::m_lang {

struct UserFunction;

struct ASTNode;
struct CallbackBuiltin;
class ClassSystem;
class CodeRegistry;
class Compiler;
class EngineCompileHost;
class EvalDriver;
class MFileResolver;
class VM;

struct RuntimeContext
{
    explicit RuntimeContext(EngineImpl &engRef);
    ~RuntimeContext();

    void shutdown() noexcept;

    // Function & user-function table (relocated from L1 FunctionRegistry).
    void registerCallbackBuiltin(keel::StringRef name, keel::Arc<CallbackBuiltin> cb);
    CallbackBuiltin *callbackBuiltin(keel::StringRef name) const;
    void adoptPausableLoop(keel::StringRef name, const keel::Arc<sys::PausableLoopPlanner> &planner);

    bool hasUserFunction(keel::StringRef name) const;
    bool hasCallableName(keel::StringRef name) const;
    void putUserFunction(keel::String key, keel::Arc<UserFunction> uf);
    void putScriptLocalUserFunction(keel::String key, keel::Arc<UserFunction> uf);
    void adoptUserFunction(keel::StringRef name, UserFunction uf, bool scriptScope = false);
    void evictUserFunction(keel::StringRef name);
    void clearUserFunctions();
    bool inScriptScope() const noexcept { return !savedScriptLocalUserFuncs.empty(); }
    const UserFunction *lookupUserFunctionLocal(keel::StringRef name) const;
    keel::Arc<UserFunction> lookupUserFunctionLocalArc(keel::StringRef name) const;
    keel::Array<keel::String> userFunctionNames(keel::Allocator *alloc = nullptr) const;

    void adoptBuiltinMSource(keel::StringRef src);
    void reinstallBuiltinSources();
    void captureScriptOrigin(UserFunction &uf) const;

    // AST fusion rules (relocated from L1 SessionContext).
    void addFusionRule(FusionRule rule);
    bool fusionEnabled() const noexcept;
    void noteFusionHit() noexcept { ++fusionHits; }
    void resetFusionHits() noexcept { fusionHits = 0u; }
    void setTreeFusion(TreeFusionMatchFn matchFn, TreeFusionExecFn execFn);
    keel::Optional<TreeFusionMatch> tryMatchTreeFusion(const ASTNode *node) const;
    bool execTreeFusion(keel::usize planId, const Value *operands, keel::usize nOperands,
                        Value &out, keel::Allocator *mr) const;

    EngineImpl &eng;
    keel::UniquePtr<CodeRegistry> codeReg;
    keel::UniquePtr<MFileResolver> mfiles;
    keel::UniquePtr<ClassSystem> classes;
    keel::UniquePtr<EngineCompileHost> compileHost;
    keel::UniquePtr<Compiler> compiler;
    keel::UniquePtr<VM> vm;
    keel::UniquePtr<EvalDriver> eval;

    keel::HashMap<keel::String, keel::Arc<CallbackBuiltin>> callbackBuiltins;
    keel::HashMap<keel::String, keel::Arc<UserFunction>> userFuncs;
    keel::HashMap<keel::String, keel::Arc<UserFunction>> scriptLocalUserFuncs;
    keel::Array<keel::HashMap<keel::String, keel::Arc<UserFunction>>> savedScriptLocalUserFuncs;
    keel::Array<keel::String> builtinMSourceTexts;

    keel::Array<FusionRule> fusionRules;
    TreeFusionMatchFn treeFusionMatchFn;
    TreeFusionExecFn treeFusionExecFn;
    keel::usize fusionHits = 0u;
};

[[nodiscard]] RuntimeContext &runtime(Engine &engine);
[[nodiscard]] RuntimeContext &runtime(EngineImpl &ei);
[[nodiscard]] const RuntimeContext *findRuntime(const Engine &engine) noexcept;
[[nodiscard]] const RuntimeContext *findRuntime(const EngineImpl &ei) noexcept;
[[nodiscard]] RuntimeContext *findRuntime(Engine &engine) noexcept;
[[nodiscard]] RuntimeContext *findRuntime(EngineImpl &ei) noexcept;

void registerEventAndLegacyBuiltins(EngineImpl &eng);
void bindMVMFrame(VM &vm, keel::usize depthFromTop, DebugFrameBinding &out);
keel::UniquePtr<IDebugSessionBackend> createMDebugSessionBackend(RuntimeContext &ctx);

} // namespace numkit::m_lang
