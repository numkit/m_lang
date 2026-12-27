// src/codegen/m_aot_backend.cpp
// Implements IAotLanguageBackend for .m files, including cross-language foreign module emission.
#include <numkit/codegen/lang_aot_backend.hpp>
#include <numkit/m_lang/codegen/driver.hpp>
#include <numkit/m_lang/codegen/ir.hpp>
#include <numkit/m_lang/codegen/keel_emitter.hpp>
#include <numkit/m_lang/codegen/project_graph.hpp>

#include <keel/exception.h>

namespace numkit::m_lang::codegen {

namespace {

using numkit::codegen::AotCliBuildRequest;
using numkit::codegen::AotTranspileResult;
using numkit::codegen::ForeignAotModuleResult;
using numkit::codegen::ForeignArgSpec;
using numkit::codegen::IAotLanguageBackend;
using numkit::codegen::InferredType;
using numkit::codegen::IrModule;
using numkit::codegen::KeelEmitOptions;
using numkit::codegen::KeelEmitResult;
using numkit::codegen::LowerMode;
using numkit::codegen::ProjectGraph;
using numkit::codegen::ProjectOptions;
using numkit::codegen::Shape;
using numkit::codegen::aot::CompileResult;

numkit::codegen::driver::BuildOptions toBuildOpts(const AotCliBuildRequest &req)
{
    numkit::codegen::driver::BuildOptions o;
    o.mode = req.mode;
    o.targetArch = req.targetArch;
    o.entryName = req.entryName.clone();
    o.exportName = req.exportName.clone();
    o.pluginNamespace = req.pluginNamespace.clone();
    o.searchPaths = req.searchPaths.clone();
    o.paramTypes = numkit::codegen::driver::parseTypeSpec(req.paramTypesSpec);
    o.emitMain = req.emitMain;
    o.enforceKeelGuidelines = req.enforceKeelGuidelines;
    return o;
}

class MAotBackend final : public IAotLanguageBackend
{
public:
    keel::StringRef langId() const noexcept override { return "m"; }
    bool handlesExtension(keel::StringRef ext) const noexcept override
    {
        return ext == ".m" || ext == ".M";
    }

    ForeignAotModuleResult emitForeignModuleToCpp(keel::StringRef filePath,
                                                  keel::ArrayRef<ForeignArgSpec> argSpecs,
                                                  LowerMode mode) const override
    {
        ForeignAotModuleResult res;
        try {
            ProjectOptions popts;
            const ProjectGraph pg = numkit::codegen::buildProjectGraphFromFile(filePath, popts);
            keel::Array<InferredType> infArgs;
            infArgs.reserve(argSpecs.size());
            for (const auto &sp : argSpecs) {
                if (sp.isRowVector)
                    infArgs.push_back(InferredType::concrete(sp.elemType, Shape::rowVector()));
                else
                    infArgs.push_back(InferredType::scalar(sp.elemType));
            }
            IrModule irMod = numkit::codegen::lowerProjectToIr(pg, infArgs.as_ref(), mode);
            KeelEmitOptions eopts;
            eopts.mode = mode;
            eopts.emitMain = false;
            const KeelEmitResult em = numkit::codegen::emitKeelCpp(irMod, eopts);
            res.ok = true;
            res.requiresSdk = em.requiresSdk;
            res.cppSource = em.cppSource.clone();
            res.entryCppName = em.entryCppName.clone();
        } catch (const keel::Exception &e) {
            res.ok = false;
            res.errorMessage = keel::String::from(e.what());
        }
        return res;
    }

    AotTranspileResult transpileFile(keel::StringRef filePath,
                                     const AotCliBuildRequest &req) const override
    {
        const KeelEmitResult em = numkit::codegen::driver::transpileFile(filePath, toBuildOpts(req));
        AotTranspileResult out;
        out.cppSource = em.cppSource.clone();
        out.entryCppName = em.entryCppName.clone();
        out.requiresSdk = em.requiresSdk;
        return out;
    }

    CompileResult compileFileToExecutable(keel::StringRef filePath,
                                          keel::StringRef outExePath,
                                          const AotCliBuildRequest &req) const override
    {
        return numkit::codegen::driver::compileFileToExecutable(filePath, outExePath, toBuildOpts(req));
    }

    CompileResult compileFileToPlugin(keel::StringRef filePath,
                                      keel::StringRef outLibPath,
                                      const AotCliBuildRequest &req) const override
    {
        return numkit::codegen::driver::compileFileToPlugin(filePath, outLibPath, toBuildOpts(req));
    }
};

} // namespace

void registerAotBackend()
{
    static const MAotBackend kBackend;
    numkit::codegen::registerAotLanguageBackend(&kBackend);
}

} // namespace numkit::m_lang::codegen
