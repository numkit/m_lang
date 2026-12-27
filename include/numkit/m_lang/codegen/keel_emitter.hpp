#pragma once
// include/numkit/m_lang/codegen/keel_emitter.hpp
//
// Pure-keel C++20 emitter over Typed Lowering IR (`IrModule`).
// Supports all 4 unified targets: PureKeel, SdkExecutable, Plugin (ABI v3),
// and JitKernel.

#include <numkit/m_lang/codegen/ir.hpp>

#include <keel/string.h>

namespace numkit::m_lang::codegen {

struct KeelEmitOptions {
    numkit::codegen::LowerMode    mode = numkit::codegen::LowerMode::SdkExecutable;
    keel::String exportName;
    keel::String pluginNamespace;
    bool         emitMain = true;

    KeelEmitOptions() noexcept = default;
    KeelEmitOptions(const KeelEmitOptions &o)
        : mode(o.mode), exportName(o.exportName.clone()),
          pluginNamespace(o.pluginNamespace.clone()), emitMain(o.emitMain)
    {}
    KeelEmitOptions &operator=(const KeelEmitOptions &o)
    {
        if (this != &o) {
            mode            = o.mode;
            exportName      = o.exportName.clone();
            pluginNamespace = o.pluginNamespace.clone();
            emitMain        = o.emitMain;
        }
        return *this;
    }
    KeelEmitOptions(KeelEmitOptions &&) noexcept = default;
    KeelEmitOptions &operator=(KeelEmitOptions &&) noexcept = default;
    ~KeelEmitOptions() noexcept = default;
};

struct KeelEmitResult {
    keel::String cppSource;
    keel::String entryCppName;
    keel::String exportName;
    bool         requiresSdk = false;

    KeelEmitResult() noexcept = default;
    KeelEmitResult(KeelEmitResult &&) noexcept = default;
    KeelEmitResult &operator=(KeelEmitResult &&) noexcept = default;
    ~KeelEmitResult() noexcept = default;
};

[[nodiscard]] KeelEmitResult emitKeelCpp(const IrModule &mod,
                                         const KeelEmitOptions &opts = {});

} // namespace numkit::m_lang::codegen
