#pragma once
#include <keel/array.h>
#include <keel/core.h>
#include <keel/hash_map.h>
#include <keel/hash_set.h>
#include <keel/string.h>
#include <numkit/engine/lang_backend.hpp>
#include <numkit/m_lang/ast.hpp>

namespace numkit::m_lang {
inline constexpr char kFigureStateVar[] = "__numkit_figstate__";
struct ElemRegion {
    keel::usize r0 = 1, r1 = 0, c0 = 1, c1 = 0;
    bool empty() const { return r1 < r0 || c1 < c0; }
    bool intersects(const ElemRegion &o) const {
        return !empty() && !o.empty() && r0 <= o.r1 && o.r0 <= r1 && c0 <= o.c1 && o.c0 <= c1;
    }
};
struct VarRegions {
    bool all = false;
    keel::Array<ElemRegion> rects;
    void setAll() { all = true; }
    void add(const ElemRegion &r) { if (!r.empty()) rects.push_back(r); }
    bool touches(const ElemRegion &r) const {
        if (all) return true;
        for (const auto &x : rects) if (x.intersects(r)) return true;
        return false;
    }
    bool touchesAll() const { return all || !rects.empty(); }
    VarRegions clone(keel::Allocator *alloc = nullptr) const {
        VarRegions cp; cp.all = all; cp.rects = rects.clone(alloc); return cp;
    }
};
using ElemAccessMap = keel::HashMap<keel::String, VarRegions>;
struct StatementFacts {
    bool wildcardReads = false;
    bool isDefinition = false;
    keel::HashSet<keel::String> reads;
    keel::HashSet<keel::String> writes;
    ElemAccessMap elemReads;
    ElemAccessMap elemWrites;
    keel::HashSet<keel::String> lhsMergeBases;
};
keel::Array<StatementFacts> computeStatementFacts(const ASTNode *program);
keel::Array<ReactiveStatementFacts> toReactiveFacts(keel::ArrayRef<StatementFacts> in);
} // namespace numkit::m_lang
