// src/runtime/debug_backend.cpp
// DebugSessionBackend implementing IDebugSessionBackend for .m code.
#include "runtime/runtime.hpp"
#include "common/bytecode.hpp"
#include "compiler/compiler.hpp"
#include "runtime/eval_driver.hpp"
#include "runtime/mfile_resolver.hpp"
#include "vm/vm.hpp"

#include <keel/exception.h>
#include <keel/format.h>
#include <numkit/engine/lang_backend.hpp>
#include <numkit/engine/spi/debug_hook.hpp>
#include <numkit/engine/spi/environment.hpp>
#include <numkit/value/error.hpp>

namespace numkit::m_lang {

namespace {
void captureMDebugError(const Error *mle, keel::StringRef msg, Engine &eng, DebugErrorState &err)
{
    err.hasError = true;
    if (mle && (mle->identifier() == "numkit:interrupted" || eng.isCancelRequested())) {
        err.cancelled = true;
        err.hasError = false;
        return;
    }
    if (!mle && eng.isCancelRequested()) {
        err.cancelled = true;
        err.hasError = false;
        return;
    }
    err.message = keel::String::from(msg);
    if (mle) {
        err.id = keel::String::from(mle->identifier().as_ref());
        err.line = mle->line();
        err.col = mle->col();
        err.file = keel::String::from(mle->funcName().as_ref());
        err.context = keel::String::from(mle->context().as_ref());
    }
    const auto &stack = engineImpl(eng).session->lastErrorStack();
    err.stack.reserve(stack.size());
    for (const auto &f : stack) {
        StackFrame sf;
        sf.file = f.file.clone();
        sf.functionName = f.name.clone();
        sf.line = keel::as<keel::u16>(keel::max<keel::i32>(keel::i32{0}, f.line));
        sf.col = keel::as<keel::u16>(keel::max<keel::i32>(keel::i32{0}, f.col));
        err.stack.push_back(keel::move(sf));
    }
    if (!stack.empty()) {
        if (!stack[0u].file.empty())
            err.file = stack[0u].file.clone();
        if (err.line <= 0 && stack[0u].line > 0)
            err.line = stack[0u].line;
        if (err.col <= 0 && stack[0u].col > 0)
            err.col = stack[0u].col;
    }
}

void bindMVMFrameImpl(VM &vm, keel::usize depthFromTop, DebugFrameBinding &out)
{
    auto frame = vm.frameViewAt(depthFromTop);
    if (!frame.chunk || !frame.registers) return;
    for (const auto &[name, reg] : frame.chunk->varMap) {
        if (reg < frame.chunk->numRegisters)
            out.framePtrs.put(name.clone(), &frame.registers[reg]);
    }
    out.assignedInFrame = frame.chunk->assignedVars.clone();
    if (frame.dynVars != nullptr) {
        for (const auto &kv : *frame.dynVars) {
            Value *slot = frame.dynVars->get(kv.key);
            if (!slot) continue;
            if (!out.framePtrs.contains(kv.key))
                out.framePtrs.put(kv.key.clone(), slot);
            if (!slot->isUnset() && !slot->isDeleted() && !out.assignedInFrame.contains(kv.key))
                out.assignedInFrame.insert(kv.key.clone());
        }
    }
    out.hiddenNames.insert(keel::String::from("pi"));
    out.hiddenNames.insert(keel::String::from("i"));
    out.hiddenNames.insert(keel::String::from("j"));
    out.hiddenNames.insert(keel::String::from("ans"));
    out.hiddenNames.insert(keel::String::from("nargin"));
    out.hiddenNames.insert(keel::String::from("nargout"));
    out.hiddenNames.insert(keel::String::from("end"));
}

class DebugSessionBackend final : public IDebugSessionBackend
{
public:
    explicit DebugSessionBackend(RuntimeContext &ctx)
        : ctx_(ctx), chunk_(keel::make_unique<BytecodeChunk>())
    {}

    keel::StringRef langId() const noexcept override { return "m"; }

    ExecStatus startSection(keel::StringRef code, keel::u32 firstLine,
                            keel::StringRef fullFileContext, keel::StringRef,
                            bool forceStepFirstLine, bool stopOnError,
                            DebugController &controller, DebugErrorState &outErr) override
    {
        auto &eimpl = ctx_.eng;
        const keel::u32 effFirstLine = keel::max<keel::u32>(1u, firstLine);
        try {
            ctx_.mfiles->refreshStaleMFiles();
            ctx_.vm->flushWorkspaceFrame();
            ast_ = ctx_.eval->parseCode(code, keel::as<keel::i32>(effFirstLine));
            auto src = keel::make_arc<const keel::String>(keel::String::from(code));
            ctx_.eval->beginScript(ast_.get(), src);
            eimpl.session->resetClearAllFlag();
            ctx_.vm->clearLastVarMap();

            if (!fullFileContext.empty()) {
                ctx_.eval->registerLocalFunctionsFromContext(fullFileContext);
            } else if (const keel::StringRef entry = primaryEntryPointOfAst(ast_.get()); !entry.empty()) {
                auto callStmt = makeNode(NodeType::EXPR_STMT, 0, 0);
                callStmt->suppressOutput = false;
                auto ident = makeNode(NodeType::IDENTIFIER, 0, 0);
                ident->strValue = keel::String::from(entry);
                callStmt->children.push_back(keel::move(ident));
                if (ast_->type != NodeType::BLOCK) {
                    auto blk = makeNode(NodeType::BLOCK, 0, 0);
                    blk->children.push_back(keel::move(ast_));
                    ast_ = keel::move(blk);
                }
                ast_->children.push_back(keel::move(callStmt));
            }
            ctx_.eval->rewriteVarHeadedCommands(ast_.get());
            *chunk_ = ctx_.compiler->compile(ast_.get(), src);
            chunk_->sourceBaseLine = effFirstLine;

            for (const auto &g : chunk_->ownGlobalDecls) {
                eimpl.session->workspaceEnv().declareGlobal(g);
                if (!eimpl.session->globalsEnv().get(g))
                    eimpl.session->globalsEnv().set(g, Value::Empty);
            }
            ctx_.vm->setStopOnError(stopOnError);
            const bool runToStop = stopOnError || eimpl.session->breakpoints().hasAnyEnabled();
            const DebugAction initial = (!forceStepFirstLine && runToStop)
                                            ? DebugAction::Continue
                                            : DebugAction::StepInto;
            ExecStatus st = ctx_.vm->startExecution(*chunk_, nullptr, 0, initial);
            if (st != ExecStatus::Paused)
                ctx_.eval->syncVMToWorkspace();
            keel::discard(controller);
            return st;
        } catch (const Error &e) {
            ctx_.eval->syncVMToWorkspace();
            captureMDebugError(&e, e.what(), eimpl.facade, outErr);
            return ExecStatus::Completed;
        } catch (const keel::Exception &e) {
            ctx_.eval->syncVMToWorkspace();
            captureMDebugError(nullptr, e.what(), eimpl.facade, outErr);
            return ExecStatus::Completed;
        }
    }

    ExecStatus resume(DebugAction action, const keel::HashMap<keel::String, Value> &overlay,
                      keel::usize selectedDepth, DebugController &, DebugErrorState &outErr) override
    {
        if (!overlay.empty())
            ctx_.vm->applyFrameOverlay(selectedDepth, overlay);
        try {
            ExecStatus st = ctx_.eval->debugResume(action);
            if (st != ExecStatus::Paused)
                ctx_.eval->syncVMToWorkspace();
            return st;
        } catch (const Error &e) {
            ctx_.eval->syncVMToWorkspace();
            captureMDebugError(&e, e.what(), ctx_.eng.facade, outErr);
            return ExecStatus::Completed;
        } catch (const keel::Exception &e) {
            ctx_.eval->syncVMToWorkspace();
            captureMDebugError(nullptr, e.what(), ctx_.eng.facade, outErr);
            return ExecStatus::Completed;
        }
    }

    void stop(const keel::HashMap<keel::String, Value> &overlay, keel::usize selectedDepth) override
    {
        if (ctx_.vm) {
            if (!overlay.empty())
                ctx_.vm->applyFrameOverlay(selectedDepth, overlay);
            ctx_.vm->abortPausedExecution();
        }
        if (ctx_.eval)
            ctx_.eval->syncVMToWorkspace();
    }

    void setStopOnError(bool enabled) override
    {
        if (ctx_.vm) ctx_.vm->setStopOnError(enabled);
    }
    bool atErrorPause() const override { return ctx_.vm && ctx_.vm->atErrorPause(); }
    keel::String errorPauseMessage() const override
    {
        return ctx_.vm ? keel::String::from(ctx_.vm->errorPauseMessage().as_ref()) : keel::String{};
    }
    void bindFrame(keel::usize depthFromTop, DebugFrameBinding &out) override
    {
        bindMVMFrameImpl(*ctx_.vm, depthFromTop, out);
    }
    keel::Array<StackFrame> callStack() const override { return {}; }

    keel::String evalInPausedScope(
        keel::StringRef code, bool applyChanges, keel::usize selectedDepth,
        keel::ArrayRef<keel::String> visibleNames,
        keel::FunctionRef<const Value *(keel::StringRef)> readVar,
        keel::FunctionRef<void(keel::StringRef, const Value &)> writeVar,
        keel::FunctionRef<void(keel::StringRef)> removeVar,
        keel::FunctionRef<void()> clearVars,
        Value &outValue, bool &outHasValue, DebugController &) override
    {
        auto &eimpl = ctx_.eng;
        auto saved = ctx_.vm->savePausedState();
        DebugHook *prevHook = eimpl.session->debugHook();
        eimpl.session->setDebugHook(nullptr);
        keel::String evalOut;
        auto prevOut = eimpl.facade.swapOutputFunc([&evalOut](keel::StringRef s) { evalOut.append(s); });
        keel::Function<void()> prevClear;
        prevClear = eimpl.facade.swapClearScreenFunc([&evalOut, &prevClear]() {
            evalOut.clear();
            if (prevClear) prevClear();
        });

        Environment tmpEnv(&eimpl.session->constantsEnv(), &eimpl.session->globalsEnv());
        for (const auto &nm : visibleNames) {
            if (const Value *vp = readVar(nm))
                tmpEnv.setLocal(nm, *vp);
        }
        Value res;
        keel::HashMap<keel::String, Value> frameOverlay;
        keel::Array<keel::String> removedNames;
        try {
            res = ctx_.eval->eval(code, &tmpEnv, false);
            outValue = res;
            outHasValue = true;
            if (applyChanges) {
                for (const auto &nm : tmpEnv.localNames()) {
                    if (const Value *vp = tmpEnv.getLocal(nm)) {
                        frameOverlay.put(nm.clone(), *vp);
                        writeVar(nm, *vp);
                    }
                }
                for (const auto &nm : visibleNames) {
                    if (!tmpEnv.getLocal(nm)) {
                        removedNames.push_back(nm.clone());
                        removeVar(nm);
                    }
                }
            }
        } catch (const keel::Exception &e) {
            evalOut = keel::format("Error: {}", e.what());
        }
        keel::discard(clearVars);
        eimpl.facade.swapClearScreenFunc(keel::move(prevClear));
        eimpl.facade.swapOutputFunc(keel::move(prevOut));
        eimpl.session->setDebugHook(prevHook);
        ctx_.vm->restorePausedState(keel::move(saved));
        if (applyChanges) {
            for (const auto &rn : removedNames)
                frameOverlay.put(rn.clone(), Value::deleted());
            if (!frameOverlay.empty())
                ctx_.vm->applyFrameOverlay(selectedDepth, frameOverlay);
        }
        return evalOut;
    }

private:
    RuntimeContext &ctx_;
    keel::UniquePtr<BytecodeChunk> chunk_;
    ASTNodePtr ast_;
};

} // namespace

void bindMVMFrame(VM &vm, keel::usize depthFromTop, DebugFrameBinding &out)
{
    bindMVMFrameImpl(vm, depthFromTop, out);
}

keel::UniquePtr<IDebugSessionBackend> createMDebugSessionBackend(RuntimeContext &ctx)
{
    return keel::make_unique<DebugSessionBackend>(ctx);
}

} // namespace numkit::m_lang
