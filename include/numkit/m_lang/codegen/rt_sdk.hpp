#pragma once
// include/numkit/m_lang/codegen/rt_sdk.hpp
//
// Hybrid SDK runtime header bridging pure-keel rt::Tensor<T> kernels with
// a thread-safe per-instance SdkSession (local Engine).
// Pure value-only bridge helpers live in L1 <numkit/codegen/rt_value_bridge.hpp>.

#include <numkit/codegen/rt_value_bridge.hpp>

#include <keel/array.h>
#include <keel/core.h>
#include <keel/memory.h>
#include <keel/ref.h>
#include <keel/smart_ptr.h>
#include <keel/string.h>

namespace numkit {
class Engine;
} // namespace numkit

namespace numkit::m_lang::codegen::rt {

// Factory hook allowing L3 bundle to supply a full StandardEngine without
// creating an L2 -> L3 dependency from m_lang onto bundle.
using SdkEngineFactoryFn = keel::UniquePtr<Engine>(*)(keel::Allocator *);
void setDefaultSdkEngineFactory(SdkEngineFactoryFn fn) noexcept;

// ── Thread-safe per-instance Engine session ─────────────────────────────
class SdkSession {
public:
    SdkSession();
    ~SdkSession();

    SdkSession(const SdkSession &) = delete;
    SdkSession &operator=(const SdkSession &) = delete;
    SdkSession(SdkSession &&) noexcept;
    SdkSession &operator=(SdkSession &&) noexcept;

    Engine       &engine() noexcept;
    const Engine &engine() const noexcept;

    void setCommandArgs(keel::ArrayRef<keel::StringRef> args);
    void setScriptOrigin(keel::StringRef filePath);
    void addSearchPath(keel::StringRef dir);
    void enableJit(keel::usize hotThreshold = 2u, bool enableBridge = true);
    void registerEmbeddedM(keel::StringRef src);
    void registerEmbeddedClass(keel::StringRef src);
    void setVar(keel::StringRef name, const Value &val);
    Value getVar(keel::StringRef name) const;

    Value call(keel::StringRef name, keel::ArrayRef<Value> args);
    void  callVoid(keel::StringRef name, keel::ArrayRef<Value> args);
    keel::Array<Value> callMulti(keel::StringRef name, keel::ArrayRef<Value> args,
                                 keel::usize nargout);
    Value getField(const Value &target, keel::StringRef name);
    void  setField(Value &target, keel::StringRef name, const Value &val);
    Value fieldCallOrIndex(const Value &target, keel::StringRef name,
                           keel::ArrayRef<Value> args, bool voidCall = false);
    Value indexOrCall(const Value &target, keel::ArrayRef<Value> subs);
    Value eval(keel::StringRef code);

private:
    struct Impl;
    keel::UniquePtr<Impl> impl_;
};

} // namespace numkit::m_lang::codegen::rt
