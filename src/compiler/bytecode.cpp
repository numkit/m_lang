// src/compiler/bytecode.cpp
#include "common/bytecode.hpp"

namespace numkit::m_lang {

VarRegEntry VarRegEntry::clone(keel::Allocator *alloc) const
{
    return VarRegEntry{name.clone(alloc), reg};
}

BytecodeChunk BytecodeChunk::clone(keel::Allocator *alloc) const
{
    BytecodeChunk cp;
    cp.code = code.clone(alloc);
    cp.constants = constants.clone(alloc);
    cp.strings = strings.clone(alloc);
    cp.name = name.clone(alloc);
    cp.parentFuncName = parentFuncName.clone(alloc);
    cp.numRegisters = numRegisters;
    cp.numParams = numParams;
    cp.numReturns = numReturns;
    cp.paramNames = paramNames.clone(alloc);
    cp.returnNames = returnNames.clone(alloc);
    cp.capturedRegisters = capturedRegisters.clone(alloc);
    cp.varMap = varMap.clone(alloc);
    cp.assignedVars = assignedVars.clone(alloc);
    cp.globalNames = globalNames.clone(alloc);
    cp.ownGlobalDecls = ownGlobalDecls.clone(alloc);
    cp.persistentNames = persistentNames.clone(alloc);
    cp.upvalueParamRegs = upvalueParamRegs.clone(alloc);
    cp.upvalueBoxRegs = upvalueBoxRegs.clone(alloc);
    cp.callSiteArgNames = callSiteArgNames.clone(alloc);
    cp.sourceMap = sourceMap.clone(alloc);
    cp.sourceCode = sourceCode;
    cp.sourceCodeFp = sourceCodeFp;
    cp.sourceBaseLine = sourceBaseLine;
    cp.hasBlockFusion = hasBlockFusion;
    cp.isAnonymous = isAnonymous;
    cp.narginReg = narginReg;
    cp.nargoutReg = nargoutReg;
    cp.vararginReg = vararginReg;
    cp.firstReturnReg = firstReturnReg;
    cp.mayUseInputname = mayUseInputname;
    cp.hasArgumentsBlock = hasArgumentsBlock;
    cp.hasArgumentsExtra = hasArgumentsExtra;
    cp.argumentsFixedParams = argumentsFixedParams;
    cp.argumentsExtraReg = argumentsExtraReg;
    cp.originKnown = originKnown;
    cp.originFs = originFs.clone(alloc);
    cp.originDir = originDir.clone(alloc);
    cp.originFile = originFile.clone(alloc);
    cp.fileSubfuncs = fileSubfuncs;
    return cp;
}

keel::StringRef fastBuiltinName(FastBuiltinId id) noexcept
{
    switch (id) {
    case FastBuiltinId::Abs:   return "abs";
    case FastBuiltinId::Floor: return "floor";
    case FastBuiltinId::Ceil:  return "ceil";
    case FastBuiltinId::Round: return "round";
    case FastBuiltinId::Fix:   return "fix";
    case FastBuiltinId::Sqrt:  return "sqrt";
    case FastBuiltinId::Exp:   return "exp";
    case FastBuiltinId::Log:   return "log";
    case FastBuiltinId::Log2:  return "log2";
    case FastBuiltinId::Log10: return "log10";
    case FastBuiltinId::Sin:   return "sin";
    case FastBuiltinId::Cos:   return "cos";
    case FastBuiltinId::Tan:   return "tan";
    case FastBuiltinId::Sign:  return "sign";
    case FastBuiltinId::IsNan: return "isnan";
    case FastBuiltinId::IsInf: return "isinf";
    case FastBuiltinId::Mod:   return "mod";
    case FastBuiltinId::Rem:   return "rem";
    case FastBuiltinId::Max:   return "max";
    case FastBuiltinId::Min:   return "min";
    case FastBuiltinId::Pow:   return "pow";
    case FastBuiltinId::Atan2: return "atan2";
    case FastBuiltinId::None:  return {};
    }
    return {};
}

namespace {

bool isMFunctionHeaderStart(keel::StringRef trimmed) noexcept
{
    if (!trimmed.starts_with("function") || trimmed.size() == 8u)
        return false;
    const char next = trimmed[8u];
    return next == ' ' || next == '\t' || next == '[' || next == '(';
}

bool mLineEndsWithEllipsis(keel::StringRef trimmed) noexcept
{
    keel::StringRef s = trimmed;
    const keel::usize pct = s.find('%');
    if (pct != keel::kInvalidIndex)
        s = s.substr(0u, pct).trim_right();
    return s.ends_with("...");
}

} // namespace

void BytecodeChunk::collectDebugExecLines(keel::Array<keel::u16> &out) const
{
    if (sourceMap.empty()) return;
    out.reserve(sourceMap.size());
    for (const auto &loc : sourceMap) {
        if (loc.line >= 1 && loc.line <= 65535)
            out.push_back(keel::as<keel::u16>(loc.line));
    }
}

bool BytecodeChunk::canSnapDebugBreakpoint(keel::u16 bpLine, keel::u16 targetLine, keel::u16 minExec) const noexcept
{
    if (isAnonymous || bpLine == 0 || bpLine >= targetLine)
        return false;
    const bool isScriptChunk = (name == "<script>");
    const bool allowFuncHeader = (!isScriptChunk && bpLine < minExec);
    if (!sourceCode || sourceCode->empty()) {
        return allowFuncHeader && name.find('>') == keel::kInvalidIndex
               && parentFuncName.empty();
    }

    const keel::StringRef src = sourceCode->as_ref();
    keel::u32 curLine = keel::max<keel::u32>(1u, sourceBaseLine);
    keel::usize pos = 0u;
    bool seenFuncHeader = false;
    bool inHeaderContinuation = false;

    while (pos <= src.size() && curLine < targetLine) {
        keel::usize nl = src.find('\n', pos);
        const keel::usize end = (nl == keel::kInvalidIndex) ? src.size() : nl;
        if (curLine >= bpLine) {
            keel::StringRef line = src.substr(pos, end - pos);
            if (!line.empty() && line.back() == '\r')
                line.remove_suffix(1u);
            const keel::StringRef trimmed = line.trim();
            if (!trimmed.empty() && trimmed[0u] != '%') {
                if (!allowFuncHeader)
                    return false;
                if (inHeaderContinuation) {
                    inHeaderContinuation = mLineEndsWithEllipsis(trimmed);
                } else if (!seenFuncHeader && isMFunctionHeaderStart(trimmed)) {
                    seenFuncHeader = true;
                    inHeaderContinuation = mLineEndsWithEllipsis(trimmed);
                } else {
                    return false;
                }
            }
        }
        if (nl == keel::kInvalidIndex)
            break;
        pos = nl + 1u;
        ++curLine;
    }
    return true;
}

void BytecodeChunk::collectDebugFrameVars(const Value *registers,
                                          keel::Array<keel::Pair<keel::String, const Value *>> &out) const
{
    if (!registers) return;
    for (const auto &entry : varMap) {
        if (entry.reg < numRegisters)
            out.push_back(keel::Pair<keel::String, const Value *>{entry.name.clone(), &registers[entry.reg]});
    }
}

} // namespace numkit::m_lang
