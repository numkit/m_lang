#pragma once
#include <keel/array.h>
#include <keel/core.h>
#include <keel/hash_map.h>
#include <keel/hash_set.h>
#include <keel/string.h>
#include <numkit/engine/lang_backend.hpp>
#include <numkit/m_lang/m_ast.hpp>

namespace numkit {
inline constexpr char kMFigureStateVar[] = "__numkit_figstate__";
struct MElemRegion {
    keel::usize r0 = 1, r1 = 0, c0 = 1, c1 = 0;
    bool empty() const { return r1 < r0 || c1 < c0; }
    bool intersects(const MElemRegion &o) const {
        return !empty() && !o.empty() && r0 <= o.r1 && o.r0 <= r1 && c0 <= o.c1 && o.c0 <= c1;
    }
};
struct MVarRegions {
    bool all = false;
    keel::Array<MElemRegion> rects;
    void setAll() { all = true; }
    void add(const MElemRegion &r) { if (!r.empty()) rects.push_back(r); }
    bool touches(const MElemRegion &r) const {
        if (all) return true;
        for (const auto &x : rects) if (x.intersects(r)) return true;
        return false;
    }
    bool touchesAll() const { return all || !rects.empty(); }
    MVarRegions clone(keel::Allocator *alloc = nullptr) const {
        MVarRegions cp; cp.all = all; cp.rects = rects.clone(alloc); return cp;
    }
};
using MElemAccessMap = keel::HashMap<keel::String, MVarRegions>;
struct MStatementFacts {
    bool wildcardReads = false;
    bool isDefinition = false;
    keel::HashSet<keel::String> reads;
    keel::HashSet<keel::String> writes;
    MElemAccessMap elemReads;
    MElemAccessMap elemWrites;
    keel::HashSet<keel::String> lhsMergeBases;
};
keel::Array<MStatementFacts> computeStatementFacts(const ASTNode *program);
keel::Array<ReactiveStatementFacts> toReactiveFacts(keel::ArrayRef<MStatementFacts> in);
} // namespace numkit
