// src/runtime/m_lang_backend.cpp
// MRuntimeContext lifecycle, MLangBackend (ILanguageBackend), MDebugSessionBackend,
// MReactiveBackend, and .m ForeignModuleSig extractor.

#include "runtime/m_runtime.hpp"
#include "common/bytecode.hpp"
#include "common/callback_builtin.hpp"
#include "common/code_registry.hpp"
#include "common/user_function.hpp"
#include "compiler/compiler.hpp"
#include "runtime/class_system.hpp"
#include "runtime/compile_host.hpp"
#include "runtime/eval_driver.hpp"
#include "runtime/m_dep_facts.hpp"
#include "runtime/mfile_resolver.hpp"
#include "vm/vm.hpp"

#include <keel/exception.h>
#include <keel/format.h>
#include <keel/math.h>
#include <numkit/engine/lang_backend.hpp>
#include <numkit/engine/spi/debug_hook.hpp>
#include <numkit/engine/spi/environment.hpp>
#include <numkit/engine/spi/func_registry.hpp>
#include <numkit/m_lang/m_ast.hpp>
#include <numkit/m_lang/m_lexer.hpp>
#include <numkit/m_lang/m_parser.hpp>
#include <numkit/value/error.hpp>

namespace numkit {

namespace {

struct PlannedLoopCallbackBuiltin final : CallbackBuiltin
{
    keel::Arc<sys::PausableLoopPlanner> planner;

    explicit PlannedLoopCallbackBuiltin(keel::Arc<sys::PausableLoopPlanner> p)
        : planner(keel::move(p))
    {}

    keel::Arc<VmContinuation> tryStart(keel::ArrayRef<Value> args, keel::usize nargout,
                                       Value *dest, Engine &eng) override
    {
        if (args.empty() || !planner || !(*planner))
            return nullptr;
        const bool isUser = mRuntime(eng).eval->isUserCodeHandle(args[0]);
        sys::PausableLoopPlan plan;
        if (!(*planner)(args, nargout, isUser, eng.allocator(), plan))
            return nullptr;
        auto cont = keel::make_arc<LoopContinuation>();
        cont->handle = keel::move(plan.handle);
        cont->n = plan.count;
        cont->dest = dest;
        cont->makeArgs = keel::move(plan.makeArgs);
        cont->pack = keel::move(plan.pack);
        cont->results.reserve(cont->n);
        return cont;
    }
};

void extractMFuncMeta(const ASTNode *fnNode, ForeignModuleSig &sig)
{
    sig.primaryName = fnNode->strValue.clone();
    sig.maxOutputs = keel::as<keel::i32>(fnNode->returnNames.size());
    for (const auto &p : fnNode->paramNames) {
        if (p.as_ref() == "varargin") sig.hasVarArgs = true;
        else sig.paramNames.push_back(p.clone());
    }
    if (fnNode->children.empty() || !fnNode->children[0]) return;
    const ASTNode *body = fnNode->children[0].get();
    for (const auto &st : body->children) {
        if (!st || st->type != NodeType::ARGUMENTS_BLOCK) continue;
        for (const auto &decl : st->children) {
            if (!decl || decl->type != NodeType::ARG_DECL) continue;
            const keel::StringRef nm = decl->strValue.as_ref();
            const keel::usize dot = nm.find('.');
            if (dot != keel::kInvalidIndex)
                sig.namedOptionFields.push_back(keel::String::from(nm.substr(dot + 1u)));
        }
    }
}

bool extractMFileExports(keel::StringRef src, keel::StringRef stem, ForeignModuleSig &sig)
{
    sig.primaryName = keel::String::from(stem);
    sig.maxOutputs = 1;
    try {
        MLexer lex(src, 1);
        keel::Array<Token> toks = lex.tokenize();
        MParser parser(keel::move(toks));
        ASTNodePtr ast = parser.parse();
        if (!ast) return true;
        const ASTNode *root = ast.get();
        if (root->type == NodeType::BLOCK) {
            for (const auto &ch : root->children) {
                if (!ch) continue;
                if (ch->type == NodeType::CLASSDEF_DEF) {
                    sig.isClassDef = true;
                    sig.primaryName = ch->strValue.clone();
                    for (const auto &mem : ch->children) {
                        if (!mem || mem->type != NodeType::FUNCTION_DEF) continue;
                        bool isStatic = false;
                        for (const auto &attr : mem->classAttrs) {
                            if (attr.as_ref() == "Static") isStatic = true;
                        }
                        if (isStatic) sig.staticMethods.push_back(mem->strValue.clone());
                        if (mem->strValue.as_ref() == sig.primaryName.as_ref()) {
                            extractMFuncMeta(mem.get(), sig);
                            sig.isClassDef = true;
                        }
                    }
                    return true;
                }
                if (ch->type == NodeType::FUNCTION_DEF) {
                    extractMFuncMeta(ch.get(), sig);
                    return true;
                }
            }
        } else if (root->type == NodeType::FUNCTION_DEF) {
            extractMFuncMeta(root, sig);
        } else if (root->type == NodeType::CLASSDEF_DEF) {
            sig.isClassDef = true;
            sig.primaryName = root->strValue.clone();
        }
        return true;
    } catch (...) {
        return true;
    }
}

BackendEvalResult toBackendEval(Engine::EvalResult &&er)
{
    BackendEvalResult r;
    r.value = keel::move(er.value);
    r.ok = er.ok;
    r.debugStop = er.debugStop;
    r.errorMessage = keel::move(er.errorMessage);
    r.errorId = keel::move(er.errorId);
    r.errorLine = er.errorLine;
    r.errorCol = er.errorCol;
    r.errorFunc = keel::move(er.errorFunc);
    r.errorFile = keel::move(er.errorFile);
    r.errorContext = keel::move(er.errorContext);
    r.errorStack = keel::move(er.errorStack);
    return r;
}

class MReactiveBackend final : public IReactiveBackend
{
public:
    explicit MReactiveBackend(MRuntimeContext &ctx) : ctx_(ctx) {}

    bool parseAndExtractFacts(keel::StringRef source,
                              keel::Array<ReactiveStatementFacts> &outFacts,
                              keel::String &outError) override
    {
        statements_.clear();
        src_ = keel::make_arc<const keel::String>(keel::String::from(source));
        try {
            Lexer lexer(source);
            Parser parser(lexer.tokenize());
            auto program = parser.parse();
            if (!program) return false;
            auto sf = computeStatementFacts(program.get());
            outFacts = toReactiveFacts(sf.as_ref());
            statements_ = keel::move(program->children);
            return true;
        } catch (const keel::Exception &e) {
            outError = keel::String::from(e.what());
            return false;
        }
    }

    keel::usize statementCount() const noexcept override { return statements_.size(); }

    Value runStatement(keel::usize index) override
    {
        ASTNode *stmt = statements_[index].get();
        if (!stmt) return Value::Empty;
        const bool had = stmt->suppressOutput;
        stmt->suppressOutput = true;
        struct Restore {
            ASTNode *n;
            bool was;
            ~Restore() { n->suppressOutput = was; }
        } restore{stmt, had};
        return ctx_.eval->evalStatement(stmt, src_);
    }

    void clear() noexcept override
    {
        statements_.clear();
        src_.reset();
    }

private:
    MRuntimeContext &ctx_;
    keel::Arc<const keel::String> src_;
    keel::Array<ASTNodePtr> statements_;
};

class MLangBackend final : public ILanguageBackend
{
public:
    explicit MLangBackend(EngineImpl &ei) : ctx_(keel::make_unique<MRuntimeContext>(ei)) {}
    ~MLangBackend() override = default;

    keel::StringRef langId() const noexcept override { return "m"; }
    bool handlesExtension(keel::StringRef ext) const noexcept override
    {
        return ext == ".m" || ext == ".M";
    }
    void collectFileExtensions(keel::Array<keel::StringRef> &out) const override
    {
        out.push_back(".m");
    }

    void onAttached(Engine &eng) override
    {
        eng.registerConstant("pi", Value::scalar(keel::kPi, eng.allocator()));
        eng.registerConstant("i", Value::complexScalar(0.0, 1.0, eng.allocator()));
        eng.registerConstant("j", Value::complexScalar(0.0, 1.0, eng.allocator()));
        for (const auto &d : engineImpl(eng).session->path())
            ctx_->mfiles->addPath(d.as_ref());
    }

    void shutdown() noexcept override { ctx_->shutdown(); }

    Value eval(keel::StringRef code, Environment *scope, bool suppressTopLevelDisplay) override
    {
        return scope ? ctx_->eval->eval(code, scope, suppressTopLevelDisplay)
                     : ctx_->eval->eval(code, suppressTopLevelDisplay);
    }
    BackendEvalResult evalSafe(keel::StringRef code) override
    {
        return toBackendEval(ctx_->eval->evalSafe(code));
    }
    BackendEvalResult evalFileSourceSafe(keel::StringRef code, bool suppressEntryDisplay) override
    {
        return toBackendEval(ctx_->eval->evalFileSourceSafe(code, suppressEntryDisplay));
    }
    BackendEvalResult evalSectionSafe(keel::StringRef code, keel::u32 firstLine,
                                      keel::StringRef fullFileContext) override
    {
        return toBackendEval(ctx_->eval->evalSectionSafe(code, keel::as<keel::i32>(firstLine), fullFileContext));
    }

    bool isUserCodeHandle(const Value &h) const noexcept override { return ctx_->eval->isUserCodeHandle(h); }
    void syncEnvRemovalsToFrame(Environment *env) override { ctx_->eval->syncEnvRemovalsToFrame(env); }
    Value callFunctionHandle(const Value &h, keel::ArrayRef<Value> args, Environment *env) override
    {
        return ctx_->eval->callFunctionHandle(h, args, env);
    }
    keel::Array<Value> callFunctionHandleMulti(const Value &h, keel::ArrayRef<Value> args,
                                               keel::usize nout, Environment *env) override
    {
        return ctx_->eval->callFunctionHandleMulti(h, args, nout, env);
    }

    const ExternalFunc *findExternal(keel::StringRef name, const Environment *env) const override
    {
        return ctx_->mfiles->findExternal(name, env);
    }
    bool hasCallable(keel::StringRef name) const override { return ctx_->hasUserFunction(name); }
    void registerClass(BuiltinClass cls) override { ctx_->classes->registerClassIfAbsent(keel::move(cls)); }
    const BuiltinClass *findClass(keel::StringRef name) const override { return ctx_->classes->findClass(name); }
    void adoptBuiltinSource(keel::StringRef src) override { ctx_->adoptBuiltinMSource(src); }
    void adoptBuiltinClassSource(keel::StringRef src) override { ctx_->classes->adoptBuiltinClassSource(src); }
    void reinstallBuiltinSources() override { ctx_->reinstallBuiltinSources(); }
    void adoptPausableLoop(keel::StringRef name, const keel::Arc<sys::PausableLoopPlanner> &planner) override
    {
        ctx_->adoptPausableLoop(name, planner);
    }

    Value isValidHandleObject(const Value &obj) const override { return ctx_->classes->isValidHandleObject(obj); }
    keel::usize collectHandleCycles() override { return ctx_->classes->collectHandleCycles(); }
    bool tryApplyBinaryOp(keel::StringRef op, const Value &lhs, const Value &rhs, Value &out) override
    {
        out = ctx_->classes->applyBinaryOp(op, lhs, rhs);
        return true;
    }
    bool tryApplyUnaryOp(keel::StringRef op, const Value &operand, Value &out) override
    {
        out = ctx_->classes->applyUnaryOp(op, operand);
        return true;
    }
    bool tryObjectSubsref(Value &self, keel::ArrayRef<Value> args, keel::usize nargout,
                          Value &out, Environment *env) override
    {
        return ctx_->classes->tryObjectSubsref(self, args, nargout, out, env);
    }

    bool tryAddPath(keel::StringRef dir) override
    {
        if (!ctx_->mfiles) return false;
        ctx_->mfiles->addPath(dir);
        return true;
    }
    bool tryRmPath(keel::StringRef dir) override
    {
        if (!ctx_->mfiles) return false;
        ctx_->mfiles->rmPath(dir);
        return true;
    }
    const keel::Array<keel::String> *customSearchPath() const noexcept override
    {
        return ctx_->mfiles ? &ctx_->mfiles->path() : nullptr;
    }
    void onSearchPathChanged() override
    {
        if (ctx_->mfiles)
            ctx_->mfiles->state().mFileMissCache.clear();
    }
    void rehashFiles() override { ctx_->mfiles->rehashMFiles(); }
    void refreshStaleFiles() override { ctx_->mfiles->refreshStaleMFiles(); }

    Environment *callerEnv(keel::usize depth) const noexcept override { return ctx_->eval->callerEnv(depth); }
    keel::i32 callerDepth() const override { return ctx_->eval->callerDepth(); }
    void assignToCaller(keel::i32 n, keel::StringRef name, Value val) override
    {
        ctx_->eval->assignToCaller(n, name, keel::move(val));
    }
    void syncEnv(Environment *env) override { ctx_->eval->syncEnv(env); }
    void forEachEnvVar(Environment *env, keel::FunctionRef<void(keel::StringRef, const Value &)> fn) const override
    {
        ctx_->eval->forEachEnvVar(env, keel::move(fn));
    }
    const Value *getEnvVar(Environment *env, keel::StringRef name) const override
    {
        return ctx_->eval->getEnvVar(env, name);
    }
    void setEnvVar(Environment *env, keel::StringRef name, Value val) override
    {
        ctx_->eval->setEnvVar(env, name, keel::move(val));
    }

    keel::usize fusionHits() const noexcept override { return ctx_->fusionHits; }
    void resetFusionHits() noexcept override { ctx_->resetFusionHits(); }

    bool inspectModuleExports(keel::StringRef src, keel::StringRef stem, ForeignModuleSig &out) const override
    {
        return extractMFileExports(src, stem, out);
    }

    bool isDebugPaused() const noexcept override { return ctx_->vm && ctx_->vm->isPaused(); }
    bool tryStartDebugCallable(keel::StringRef target, keel::ArrayRef<Value> args, keel::usize,
                               DebugAction action, ExecStatus &outStatus) override
    {
        const auto rh = ctx_->eval->resolveFuncHandle(target, &ctx_->eng.session->workspaceEnv());
        if (rh.kind != ResolvedHandle::Kind::CompiledChunk || !rh.chunk)
            return false;
        outStatus = ctx_->vm->startExecution(*rh.chunk, args.data(), args.size(), action);
        return true;
    }
    ExecStatus resumeDebugCallable(DebugAction action) override { return ctx_->eval->debugResume(action); }
    Value takeDebugCallableResult() override { return ctx_->vm->takeResult(); }
    void bindPausedDebugFrame(keel::usize depthFromTop, DebugFrameBinding &out) override
    {
        bindMVMFrame(*ctx_->vm, depthFromTop, out);
    }

    keel::UniquePtr<IDebugSessionBackend> createDebugSessionBackend(Engine &) override
    {
        return createMDebugSessionBackend(*ctx_);
    }
    keel::UniquePtr<IReactiveBackend> createReactiveBackend(Engine &) override
    {
        return keel::make_unique<MReactiveBackend>(*ctx_);
    }

    MRuntimeContext &context() noexcept { return *ctx_; }
    const MRuntimeContext &context() const noexcept { return *ctx_; }

private:
    keel::UniquePtr<MRuntimeContext> ctx_;
};

} // namespace

MRuntimeContext::MRuntimeContext(EngineImpl &engRef)
    : eng(engRef)
{
    codeReg = keel::make_unique<CodeRegistry>();
    mfiles = keel::make_unique<MFileResolver>(eng);
    classes = keel::make_unique<ClassSystem>(eng);
    compileHost = keel::make_unique<EngineCompileHost>(eng.facade, *codeReg);
    compiler = keel::make_unique<Compiler>(*compileHost);
    vm = keel::make_unique<VM>(eng.facade, *codeReg);
    eval = keel::make_unique<EvalDriver>(eng);
}

MRuntimeContext::~MRuntimeContext()
{
    vm.reset();
    compiler.reset();
    compileHost.reset();
    codeReg.reset();
    scriptLocalUserFuncs.clear();
    savedScriptLocalUserFuncs.clear();
    userFuncs.clear();
    callbackBuiltins.clear();
    if (classes) {
        classes->state().classDefAst.clear();
        classes->state().classDefs.clear();
        classes->state().classes.clear();
    }
    eval.reset();
    classes.reset();
    mfiles.reset();
}

void MRuntimeContext::shutdown() noexcept
{
    if (classes)
        classes->teardownAllHandleStates();
}

void MRuntimeContext::registerCallbackBuiltin(keel::StringRef name, keel::Arc<CallbackBuiltin> cb)
{
    callbackBuiltins.put(keel::String::from(name), keel::move(cb));
    eng.bumpCallCacheEpoch();
}

CallbackBuiltin *MRuntimeContext::callbackBuiltin(keel::StringRef name) const
{
    const auto *p = callbackBuiltins.get(name);
    return p ? p->get() : nullptr;
}

void MRuntimeContext::adoptPausableLoop(keel::StringRef name,
                                        const keel::Arc<sys::PausableLoopPlanner> &planner)
{
    if (!planner || !(*planner)) return;
    registerCallbackBuiltin(name, keel::make_arc<PlannedLoopCallbackBuiltin>(planner));
}

bool MRuntimeContext::hasUserFunction(keel::StringRef name) const
{
    return scriptLocalUserFuncs.contains(name) || userFuncs.contains(name);
}

bool MRuntimeContext::hasCallableName(keel::StringRef name) const
{
    return eng.funcs->hasDirectExternalFunction(name)
        || !mfiles->bareNameSource(name).empty()
        || lookupUserFunctionLocal(name) != nullptr;
}

void MRuntimeContext::putUserFunction(keel::String key, keel::Arc<UserFunction> uf)
{
    userFuncs.put(keel::move(key), keel::move(uf));
}

void MRuntimeContext::putScriptLocalUserFunction(keel::String key, keel::Arc<UserFunction> uf)
{
    scriptLocalUserFuncs.put(keel::move(key), keel::move(uf));
}

void MRuntimeContext::clearUserFunctions()
{
    userFuncs.clear();
    eng.funcs->clearAllPersistent();
    if (codeReg) codeReg->clearWorkspace();
    eng.bumpCallCacheEpoch();
}

keel::Array<keel::String> MRuntimeContext::userFunctionNames(keel::Allocator *alloc) const
{
    keel::Array<keel::String> names(alloc);
    names.reserve(userFuncs.size());
    for (const auto &[k, _] : userFuncs)
        names.push_back(k.clone(alloc));
    return names;
}

void MRuntimeContext::reinstallBuiltinSources()
{
    for (const auto &src : builtinMSourceTexts)
        adoptBuiltinMSource(src);
    for (const auto &src : classes->state().builtinClassSourceTexts)
        classes->adoptBuiltinClassSource(src);
}

void MRuntimeContext::captureScriptOrigin(UserFunction &uf) const
{
    uf.originKnown = true;
    if (const keel::String *f = eng.session->currentScriptFile())
        uf.sourceFile.assign(f->as_ref());
    if (const keel::String *d = eng.session->currentScriptDir())
        uf.sourceDir.assign(d->as_ref());
    if (const keel::String *o = eng.session->currentScriptOrigin())
        uf.sourceFs.assign(o->as_ref());
}

void MRuntimeContext::addFusionRule(FusionRule rule)
{
    fusionRules.push_back(keel::move(rule));
}

bool MRuntimeContext::fusionEnabled() const noexcept
{
    return eng.session->state().fusionEnabled
        && (!fusionRules.empty() || static_cast<bool>(treeFusionMatchFn));
}

void MRuntimeContext::setTreeFusion(TreeFusionMatchFn matchFn, TreeFusionExecFn execFn)
{
    treeFusionMatchFn = keel::move(matchFn);
    treeFusionExecFn = keel::move(execFn);
}

keel::Optional<TreeFusionMatch> MRuntimeContext::tryMatchTreeFusion(const ASTNode *node) const
{
    return treeFusionMatchFn ? treeFusionMatchFn(node) : keel::kNullOpt;
}

bool MRuntimeContext::execTreeFusion(keel::usize planId, const Value *operands, keel::usize nOperands,
                                     Value &out, keel::Allocator *mr) const
{
    return treeFusionExecFn ? treeFusionExecFn(planId, operands, nOperands, out, mr) : false;
}

namespace m_lang {

void install(Engine &engine)
{
    if (engine.findLanguageBackend("m"))
        return;
    engine.registerLanguageBackend(keel::make_unique<MLangBackend>(engineImpl(engine)));
}

void ensureInstalled(Engine &engine)
{
    install(engine);
}

void addFusionRule(Engine &engine, FusionRule rule)
{
    mRuntime(engine).addFusionRule(keel::move(rule));
}

void setTreeFusion(Engine &engine, TreeFusionMatchFn matchFn, TreeFusionExecFn execFn)
{
    mRuntime(engine).setTreeFusion(keel::move(matchFn), keel::move(execFn));
}

} // namespace m_lang

const MRuntimeContext *findMRuntime(const Engine &engine) noexcept
{
    const auto *b = static_cast<const MLangBackend *>(engine.findLanguageBackend("m"));
    return b ? &b->context() : nullptr;
}

const MRuntimeContext *findMRuntime(const EngineImpl &ei) noexcept
{
    return findMRuntime(ei.facade);
}

MRuntimeContext *findMRuntime(Engine &engine) noexcept
{
    auto *b = static_cast<MLangBackend *>(engine.findLanguageBackend("m"));
    return b ? &b->context() : nullptr;
}

MRuntimeContext *findMRuntime(EngineImpl &ei) noexcept
{
    return findMRuntime(ei.facade);
}

MRuntimeContext &mRuntime(Engine &engine)
{
    m_lang::ensureInstalled(engine);
    return *findMRuntime(engine);
}

MRuntimeContext &mRuntime(EngineImpl &ei)
{
    return mRuntime(ei.facade);
}

} // namespace numkit
