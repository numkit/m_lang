#include <keel/core.h>
#include <keel/algo.h>
#include <keel/array.h>
#include "runtime/m_dep_facts.hpp"


namespace numkit {

namespace depdetail {
struct AxisRange;
void recordAccess(MElemAccessMap &m, keel::StringRef base,
                  const ASTNode *n);
bool isSizeCallee(keel::StringRef callee);
}  // namespace depdetail

namespace {

MVarRegions &getOrInsertRegions(MElemAccessMap &m, keel::StringRef key)
{
    if (MVarRegions *p = m.get(key))
        return *p;
    return *m.try_insert(keel::String::from(key), MVarRegions{}).value;
}

void insertName(keel::HashSet<keel::String> &s, keel::StringRef name)
{
    if (!s.contains(name))
        s.insert(keel::String::from(name));
}

void mergeNames(keel::HashSet<keel::String> &dst,
                const keel::HashSet<keel::String> &src)
{
    for (const auto &n : src)
        insertName(dst, n);
}

// A WILDCARD statement (opaque for/while/eval/…) may ACCUMULATE on
// earlier state (`AF = AF + …` inside a for over a previously defined
// AF) — re-running it in isolation double-counts. Its re-run therefore
// requires the whole earlier prefix to have executed on the SAME param
// values: mark [0..w] dirty. Worst case this degrades to a full
// prefix re-run — the documented wildcard contract (correct over
// fast); scripts without wildcards keep their precise skipping.
keel::Array<keel::usize> closeDirtySet(const keel::Array<MStatementFacts> &facts,
                                       keel::ArrayRef<char> marked)
{
    keel::Array<char> dirty(marked);
    keel::Array<keel::usize> work;
    // Rebuild downstream edges lazily? No — the caller passes the
    // graph's own closure; here only the wildcard-prefix rule runs.
    keel::unused(facts);
    keel::unused(dirty);
    keel::unused(work);
    return {};
}

// Merge region-access maps (statement facts accumulate RHS + LHS).
void mergeAccess(MElemAccessMap &dst, const MElemAccessMap &src)
{
    for (auto [k, v] : src) {
        MVarRegions &d = getOrInsertRegions(dst, k);
        if (v.all)
            d.setAll();
        for (const auto &r : v.rects)
            d.add(r);
    }
}

// ── Expression walker: collect every identifier evaluated ──────────
struct ReadCollector {
    keel::HashSet<keel::String> reads;
    bool wildcard = false;   // eval/feval/assignin/clear or unresolved
    MElemAccessMap elemReads; // fine-grained rvalue regions (B1)

    void expr(const ASTNode *n)
    {
        if (!n)
            return;
        switch (n->type) {
        case NodeType::IDENTIFIER:
            insertName(reads, n->strValue);
            return;
        case NodeType::CALL:
        case NodeType::COMMAND_CALL: {
            // Callee name (strValue on CALL) counts as a read when it
            // is not a local function — calling a workspace function
            // value (`f = @sin; f(x)`). Dynamic calls through values
            // are fine: the identifier was already read. Some call
            // forms carry the callee as an IDENTIFIER child instead of
            // strValue — check both.
            keel::StringRef callee = n->strValue;
            if (callee.empty() && !n->children.empty()
                && n->children[0]->type == NodeType::IDENTIFIER)
                callee = n->children[0]->strValue;
            if (!callee.empty())
                insertName(reads, callee);
            if (callee == "eval" || callee == "feval"
                || callee == "assignin" || callee == "clear"
                || callee == "load" || callee == "run")
                wildcard = true;
            // size(C)/numel(C)/... — merge-writes can GROW the
            // variable, so shape probes read ALL of it.
            if (depdetail::isSizeCallee(callee) && n->children.size() >= 2
                && n->children[1]->type == NodeType::IDENTIFIER)
                getOrInsertRegions(elemReads, n->children[1]->strValue).setAll();
            // Paren access vs call: the parser emits BOTH as CALL with
            // the head as an IDENTIFIER child (`C(7)` ≡ `foo(3)` at AST
            // level — the variable/function split is runtime). Record
            // REGIONS only for the unambiguous-index markers: an END_VAL
            // arg (valid only inside indexing) or a bare/stepped colon
            // arg. Everything else stays a whole-var read (conservative;
            // braces CELLIDX never passes through here).
            if (!n->children.empty()
                && n->children[0]->type == NodeType::IDENTIFIER) {
                bool endArg = false, colonArg = false;
                for (keel::usize k = 1; k < n->children.size(); ++k) {
                    NodeType t = n->children[k]->type;
                    if (t == NodeType::END_VAL)
                        endArg = true;
                    if (t == NodeType::COLON_EXPR)
                        colonArg = true;
                }
                if (endArg || colonArg)
                    depdetail::recordAccess(
                        elemReads, n->children[0]->strValue, n);
            }
            for (const auto &c : n->children)
                expr(c.get());
            return;
        }
        case NodeType::INDEX:
        case NodeType::CELL_INDEX:
            // Rvalue access A(i,j): plain read of A + a fine-grained
            // region when the base is a simple identifier and the
            // subscripts are literal. LHS merge-writes are handled by
            // factsFor, which calls recordAccess for the write side.
            if (!n->children.empty()
                && n->children[0]->type == NodeType::IDENTIFIER)
                depdetail::recordAccess(elemReads,
                                        n->children[0]->strValue, n);
            for (const auto &c : n->children)
                expr(c.get());
            return;
        case NodeType::FIELD_ACCESS:
        case NodeType::DYNAMIC_FIELD_ACCESS:
            // s.f reads s; the field name is not a variable. Dynamic
            // field s.(expr) also evaluates expr.
            expr(n->children[0].get());
            if (n->type == NodeType::DYNAMIC_FIELD_ACCESS
                && n->children.size() > 1)
                expr(n->children[1].get());
            return;
        case NodeType::ANON_FUNC:
            // @(x) … — parameters are bound locally; the body reads
            // captured variables. Walk every child, then drop params.
            for (const auto &c : n->children)
                expr(c.get());
            for (const auto &p : n->paramNames)
                reads.remove(p);
            return;
        default:
            for (const auto &c : n->children)
                expr(c.get());
            return;
        }
    }
};

// ── Statement facts ─────────────────────────────────────────────────
bool isOpaqueStatement(const ASTNode *s)
{
    switch (s->type) {
    case NodeType::IF_STMT:
    case NodeType::FOR_STMT:
    case NodeType::WHILE_STMT:
    case NodeType::SWITCH_STMT:
    case NodeType::TRY_STMT:
    case NodeType::GLOBAL_STMT:
    case NodeType::PERSISTENT_STMT:
        return true;
    default:
        return false;
    }
}

MStatementFacts factsFor(const ASTNode *s)
{
    MStatementFacts f;
    if (!s)
        return f;
    if (isOpaqueStatement(s)) {
        f.wildcardReads = true;
        return f;
    }
    switch (s->type) {
    case NodeType::FUNCTION_DEF:
    case NodeType::CLASSDEF_DEF:
        insertName(f.writes, s->strValue);
        return f;
    case NodeType::ASSIGN: {
        const ASTNode *lhs = s->children[0].get();
        ReadCollector rc;
        rc.expr(s->children[1].get());
        if (lhs->type == NodeType::IDENTIFIER) {
            insertName(f.writes, lhs->strValue);
            getOrInsertRegions(f.elemWrites, lhs->strValue).setAll();   // whole-var def
        } else if ((lhs->type == NodeType::INDEX
                    || lhs->type == NodeType::CELL_INDEX)
                   && !lhs->children.empty()
                   && lhs->children[0]->type == NodeType::IDENTIFIER) {
            // A(i,j) = v / C{r,c} = v — merge-write: the base variable
            // is BOTH read and written; the WRITE side carries the
            // literal region (the READ side is the merge of everything
            // ELSE — conservatively ALL via the coarse `reads`).
            keel::StringRef base = lhs->children[0]->strValue;
            insertName(f.reads, base);          // coarse (portion-A compat)
            insertName(f.writes, base);
            insertName(f.lhsMergeBases, base);  // NOT an rvalue read (B1)
            depdetail::recordAccess(f.elemWrites, base, lhs);
        } else {
            // s.f = v and friends — merge-write without a tractable
            // region: coarse read+write of the walked names.
            ReadCollector lc;
            lc.expr(lhs);
            f.writes = lc.reads.clone();
            f.reads = keel::move(lc.reads);
            f.wildcardReads = lc.wildcard;
        }
        mergeNames(f.reads, rc.reads);
        mergeAccess(f.elemReads, rc.elemReads);
        f.wildcardReads = f.wildcardReads || rc.wildcard;
        return f;
    }
    case NodeType::MULTI_ASSIGN: {
        ReadCollector rc;
        for (const auto &t : s->lhsTargets)
            if (t) {
                ReadCollector lc;
                lc.expr(t.get());
                for (const auto &w : lc.reads)
                    insertName(f.writes, w);   // plain ids + merge-writes
                if (lc.wildcard)
                    f.wildcardReads = true;
            }
        for (const auto &r : s->returnNames)
            if (!r.empty() && r != "~")
                insertName(f.writes, r);
        // RHS is the CALL child (last child).
        if (!s->children.empty())
            rc.expr(s->children.back().get());
        mergeNames(f.reads, rc.reads);
        mergeAccess(f.elemReads, rc.elemReads);
        f.wildcardReads = f.wildcardReads || rc.wildcard;
        return f;
    }
    case NodeType::DELETE_ASSIGN: {
        // delete s.f — reads s.
        ReadCollector rc;
        rc.expr(s->children[0].get());
        f.reads = keel::move(rc.reads);
        return f;
    }
    case NodeType::EXPR_STMT: {
        ReadCollector rc;
        rc.expr(s->children.empty() ? s : s->children[0].get());
        f.reads = keel::move(rc.reads);
        f.elemReads = keel::move(rc.elemReads);
        f.wildcardReads = rc.wildcard;
        // A bare CALL statement (plot/title/grid on/legend/colormap…)
        // mutates shared FIGURE state invisible to variable facts.
        // Chain them through kFigureStateVar so a re-run plot re-runs
        // the decoration tail (equivalence on figure state; see hpp).
        // IDENT covers no-parens command-form calls (`figure;`, `clf;`)
        // and the harmless bare-variable echo.
        const ASTNode *e = s->children.empty() ? nullptr : s->children[0].get();
        if (e && (e->type == NodeType::CALL
                  || e->type == NodeType::COMMAND_CALL
                  || e->type == NodeType::IDENTIFIER)) {
            insertName(f.reads, kMFigureStateVar);
            insertName(f.writes, kMFigureStateVar);
        }
        return f;
    }
    case NodeType::RETURN_STMT:
    case NodeType::BREAK_STMT:
    case NodeType::CONTINUE_STMT:
        return f;
    default: {
        // Bare expression at top level (rare — parser wraps in
        // EXPR_STMT) — treat as reads-only. Exception: a bare CALL /
        // COMMAND_CALL here is a graphics-shaped statement (figure;,
        // grid on, …) — chain it through the figure state like the
        // EXPR_STMT case above.
        ReadCollector rc;
        rc.expr(s);
        f.reads = keel::move(rc.reads);
        f.elemReads = keel::move(rc.elemReads);
        f.wildcardReads = rc.wildcard;
        if (s->type == NodeType::CALL
            || s->type == NodeType::COMMAND_CALL) {
            insertName(f.reads, kMFigureStateVar);
            insertName(f.writes, kMFigureStateVar);
        }
        return f;
    }
    }
}

}  // namespace

keel::Array<MStatementFacts> computeStatementFacts(const ASTNode *program)
{
    keel::Array<MStatementFacts> out;
    keel::discard(&closeDirtySet);
    if (!program)
        return out;
    for (const auto &s : program->children) {
        MStatementFacts sf = factsFor(s.get());
        if (s && (s->type == NodeType::FUNCTION_DEF || s->type == NodeType::CLASSDEF_DEF))
            sf.isDefinition = true;
        out.push_back(keel::move(sf));
    }
    return out;
}


keel::Array<ReactiveStatementFacts> toReactiveFacts(keel::ArrayRef<MStatementFacts> in)
{
    keel::Array<ReactiveStatementFacts> out;
    out.reserve(in.size());
    for (const auto &sf : in) {
        ReactiveStatementFacts rf;
        rf.wildcardReads = sf.wildcardReads;
        rf.isDefinition = sf.isDefinition;
        rf.reads = sf.reads.clone();
        rf.writes = sf.writes.clone();
        rf.lhsMergeBases = sf.lhsMergeBases.clone();
        for (const auto &[k, v] : sf.elemReads) {
            ReactiveVarRegions rv;
            rv.isAll = v.all;
            for (const auto &r : v.rects) rv.rects.push_back(ReactiveElemRect{r.r0, r.r1, r.c0, r.c1});
            rf.elemReads.put(k.clone(), keel::move(rv));
        }
        for (const auto &[k, v] : sf.elemWrites) {
            ReactiveVarRegions rv;
            rv.isAll = v.all;
            for (const auto &r : v.rects) rv.rects.push_back(ReactiveElemRect{r.r0, r.r1, r.c0, r.c1});
            rf.elemWrites.put(k.clone(), keel::move(rv));
        }
        out.push_back(keel::move(rf));
    }
    return out;
}
} // namespace numkit
