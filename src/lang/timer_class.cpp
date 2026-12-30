// src/lang/timer_class.cpp
//
// Cooperative single-thread `timer` handle class, `start`, `stop`, `delete`,
// `timerfind`, `timerfindall`, and deadline scheduler (`pumpDueTimers`).

#include "lang/lang_internal.hpp"
#include "runtime/class_system.hpp"
#include "runtime/runtime.hpp"

#include <keel/array.h>
#include <keel/core.h>
#include <keel/format.h>
#include <keel/math.h>
#include <keel/memory.h>
#include <keel/ref.h>
#include <keel/small_array.h>
#include <keel/smart_ptr.h>
#include <keel/string.h>
#include <keel/time.h>

#include <numkit/engine/engine.hpp>
#include <numkit/engine/engine_attachment.hpp>
#include <numkit/engine/spi/engine_impl.hpp>
#include <numkit/engine/spi/runtime_utils.hpp>
#include <numkit/m_lang/lang.hpp>
#include <numkit/value/argcheck.hpp>
#include <numkit/value/cell_ops.hpp>
#include <numkit/value/datatypes.hpp>
#include <numkit/value/error.hpp>
#include <numkit/value/object.hpp>
#include <numkit/value/value.hpp>

namespace numkit::m_lang {

namespace {

constexpr keel::StringRef kTimerRegistryKey = "m_lang.timers";

struct TimerPayload final : public NativePayload
{
    keel::String name;
    keel::String tag;
    keel::f64 period = 1.0;
    keel::f64 startDelay = 0.0;
    keel::String executionMode = keel::String::from("singleShot");
    keel::String busyMode = keel::String::from("drop");
    keel::String objectVisibility = keel::String::from("on");
    keel::f64 tasksToExecute = keel::Limits<keel::f64>::infinity();
    keel::u64 tasksExecuted = 0u;
    bool running = false;
    bool inCallback = false;
    keel::u32 queuedTicks = 0u;
    keel::u64 nextDueNs = 0u;
    keel::u64 lastFireNs = 0u;
    keel::f64 instantPeriod = keel::Limits<keel::f64>::quiet_nan();
    keel::f64 totalIntervalSec = 0.0;
    Value timerFcn;
    Value startFcn;
    Value stopFcn;
    Value errorFcn;
    Value userData;

    explicit TimerPayload(keel::Allocator *mr)
        : timerFcn(Value::matrix(0u, 0u, ValueType::DOUBLE, mr))
        , startFcn(Value::matrix(0u, 0u, ValueType::DOUBLE, mr))
        , stopFcn(Value::matrix(0u, 0u, ValueType::DOUBLE, mr))
        , errorFcn(Value::matrix(0u, 0u, ValueType::DOUBLE, mr))
        , userData(Value::matrix(0u, 0u, ValueType::DOUBLE, mr))
    {}

    keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override
    {
        auto *res = alloc ? alloc : keel::default_allocator();
        auto p = keel::make_arc_in<TimerPayload>(res, res);
        p->name = name.clone(res);
        p->tag = tag.clone(res);
        p->period = period;
        p->startDelay = startDelay;
        p->executionMode = executionMode.clone(res);
        p->busyMode = busyMode.clone(res);
        p->objectVisibility = objectVisibility.clone(res);
        p->tasksToExecute = tasksToExecute;
        p->timerFcn = timerFcn;
        p->startFcn = startFcn;
        p->stopFcn = stopFcn;
        p->errorFcn = errorFcn;
        p->userData = userData;
        return p;
    }

    keel::StringRef concreteClassName() const noexcept override { return "timer"; }
};

class TimerRegistryAttachment final : public EngineAttachment
{
public:
    keel::Array<keel::Arc<ObjectState>> timers;
    keel::u64 nextSerial = 1u;

    void onClearAll() override
    {
        for (keel::usize i = 0u; i < timers.size(); ++i) {
            if (ObjectState *st = timers[i].get()) {
                if (auto *p = dynamic_cast<TimerPayload *>(st->native.get())) { p->running = false; p->queuedTicks = 0u; }
                st->deleted = true; st->props.clear(); st->native.reset();
            }
        }
        timers.clear();
    }

    bool deleteObjectHandles(const Value &obj) override
    {
        if (!obj.isObject() || objects::classNameRef(obj) != "timer") return false;
        for (keel::usize i = 0u; i < objects::count(obj); ++i)
            if (ObjectState *st = objects::stateArcAt(obj, i).get()) destroyState(st);
        return true;
    }

    void destroyState(ObjectState *st) noexcept
    {
        if (!st) return;
        if (auto *p = dynamic_cast<TimerPayload *>(st->native.get())) { p->running = false; p->queuedTicks = 0u; }
        for (keel::usize i = timers.size(); i > 0u; --i)
            if (timers[i - 1u].get() == st) timers.remove_at(i - 1u);
        st->deleted = true; st->props.clear(); st->native.reset();
    }

    void pruneDeleted() noexcept
    {
        for (keel::usize i = timers.size(); i > 0u; --i) {
            if (!timers[i - 1u] || timers[i - 1u]->deleted || !timers[i - 1u]->native)
                timers.remove_at(i - 1u);
        }
    }
};

TimerRegistryAttachment &ensureTimerRegistry(Engine &eng)
{
    if (auto *att = dynamic_cast<TimerRegistryAttachment *>(eng.findAttachment(kTimerRegistryKey)))
        return *att;
    return dynamic_cast<TimerRegistryAttachment &>(
        eng.setAttachment(kTimerRegistryKey, keel::make_unique<TimerRegistryAttachment>()));
}

const TimerRegistryAttachment *findTimerRegistry(const Engine &eng) noexcept
{
    return dynamic_cast<const TimerRegistryAttachment *>(eng.findAttachment(kTimerRegistryKey));
}

TimerPayload *requireTimerPayload(ObjectState *st)
{
    if (!st || st->deleted || !st->native)
        throw Error("Invalid or deleted timer object.", 0, 0, "timer", "", "numkit:timer:InvalidObject");
    auto *p = dynamic_cast<TimerPayload *>(st->native.get());
    if (!p)
        throw Error("Invalid timer payload.", 0, 0, "timer", "", "numkit:timer:InvalidObject");
    return p;
}

const TimerPayload *requireTimerPayloadConst(const ObjectState *st)
{
    if (!st || st->deleted || !st->native)
        throw Error("Invalid or deleted timer object.", 0, 0, "timer", "", "numkit:timer:InvalidObject");
    const auto *p = dynamic_cast<const TimerPayload *>(st->native.get());
    if (!p)
        throw Error("Invalid timer payload.", 0, 0, "timer", "", "numkit:timer:InvalidObject");
    return p;
}

void validateCallbackValue(const Value &v, keel::StringRef propName)
{
    if (v.isEmpty() || v.isFuncHandle() || v.isText())
        return;
    if (v.isCell() && v.numel() >= 1u && cells::at(v, 0u).isFuncHandle())
        return;
    throw Error(keel::format("timer: '{}' must be a function handle, cell array callback, text, or empty.",
                             propName).c_str(),
                0, 0, "timer", "", "numkit:timer:InvalidCallback");
}

Value makeTimerEventStruct(keel::StringRef evtType, keel::StringRef errMsg,
                           keel::StringRef errId, keel::Allocator *mr)
{
    Value timeVec = Value::matrix(1u, 6u, ValueType::DOUBLE, mr);
    keel::f64 *td = timeVec.dataMut<keel::f64>();
    td[0] = 1970.0; td[1] = 1.0; td[2] = 1.0; td[3] = 0.0; td[4] = 0.0;
    td[5] = keel::as<keel::f64>(keel::monotonic_ns()) * 1e-9;

    keel::SmallArray<Value, 6> dataArgs;
    dataArgs.push_back(Value::fromString("time", mr));
    dataArgs.push_back(keel::move(timeVec));
    if (!errMsg.empty() || evtType == "ErrorFcn") {
        dataArgs.push_back(Value::fromString("message", mr));
        dataArgs.push_back(Value::fromString(errMsg, mr));
        dataArgs.push_back(Value::fromString("msgid", mr));
        dataArgs.push_back(Value::fromString(errId, mr));
    }
    Value topArgs[4] = {
        Value::fromString("Type", mr), Value::fromString(evtType, mr),
        Value::fromString("Data", mr), numkit::structure(dataArgs.as_ref(), mr),
    };
    return numkit::structure(keel::ArrayRef<Value>(topArgs, 4u), mr);
}

void invokeTimerCallback(Engine &eng, const Value &cb, const Value &timerVal,
                         keel::StringRef evtType, keel::StringRef errMsg = {},
                         keel::StringRef errId = {})
{
    if (cb.isEmpty())
        return;
    keel::Allocator *mr = eng.allocator();
    const Value evt = makeTimerEventStruct(evtType, errMsg, errId, mr);
    if (cb.isFuncHandle()) {
        Value callArgs[2] = {timerVal, evt};
        keel::discard(eng.callFunctionHandleMulti(cb, keel::ArrayRef<Value>(callArgs, 2u), 0u));
    } else if (cb.isCell() && cb.numel() >= 1u) {
        const Value &fn = cells::at(cb, 0u);
        keel::Array<Value> callArgs(mr);
        callArgs.reserve(1u + cb.numel());
        callArgs.push_back(timerVal);
        callArgs.push_back(evt);
        for (keel::usize i = 1u; i < cb.numel(); ++i)
            callArgs.push_back(cells::at(cb, i));
        keel::discard(eng.callFunctionHandleMulti(fn, callArgs.as_ref(), 0u));
    } else if (cb.isText()) {
        const keel::String expr = cb.toString();
        if (!expr.empty())
            keel::discard(eng.eval(expr.as_ref(), /*suppressTopLevelDisplay=*/true));
    }
}

bool getTimerProp(const TimerPayload &p, keel::StringRef name, Value &out, keel::Allocator *mr)
{
    if (name.equals_ignore_ascii_case("Name")) { out = Value::fromString(p.name.as_ref(), mr); return true; }
    if (name.equals_ignore_ascii_case("Tag")) { out = Value::fromString(p.tag.as_ref(), mr); return true; }
    if (name.equals_ignore_ascii_case("Type")) { out = Value::fromString("timer", mr); return true; }
    if (name.equals_ignore_ascii_case("Running")) { out = Value::fromString(p.running ? "on" : "off", mr); return true; }
    if (name.equals_ignore_ascii_case("ExecutionMode")) { out = Value::fromString(p.executionMode.as_ref(), mr); return true; }
    if (name.equals_ignore_ascii_case("BusyMode")) { out = Value::fromString(p.busyMode.as_ref(), mr); return true; }
    if (name.equals_ignore_ascii_case("ObjectVisibility")) { out = Value::fromString(p.objectVisibility.as_ref(), mr); return true; }
    if (name.equals_ignore_ascii_case("Period")) { out = Value::scalar(p.period, mr); return true; }
    if (name.equals_ignore_ascii_case("StartDelay")) { out = Value::scalar(p.startDelay, mr); return true; }
    if (name.equals_ignore_ascii_case("TasksExecuted")) { out = Value::scalar(keel::as<keel::f64>(p.tasksExecuted), mr); return true; }
    if (name.equals_ignore_ascii_case("TasksToExecute")) { out = Value::scalar(p.tasksToExecute, mr); return true; }
    if (name.equals_ignore_ascii_case("InstantPeriod")) { out = Value::scalar(p.instantPeriod, mr); return true; }
    if (name.equals_ignore_ascii_case("AveragePeriod")) {
        const keel::f64 avg = (p.tasksExecuted >= 2u)
            ? (p.totalIntervalSec / keel::as<keel::f64>(p.tasksExecuted - 1u))
            : keel::Limits<keel::f64>::quiet_nan();
        out = Value::scalar(avg, mr);
        return true;
    }
    if (name.equals_ignore_ascii_case("TimerFcn")) { out = p.timerFcn; return true; }
    if (name.equals_ignore_ascii_case("StartFcn")) { out = p.startFcn; return true; }
    if (name.equals_ignore_ascii_case("StopFcn")) { out = p.stopFcn; return true; }
    if (name.equals_ignore_ascii_case("ErrorFcn")) { out = p.errorFcn; return true; }
    if (name.equals_ignore_ascii_case("UserData")) { out = p.userData; return true; }
    return false;
}

bool setTimerProp(TimerPayload &p, keel::StringRef name, const Value &val)
{
    if (name.equals_ignore_ascii_case("Running") || name.equals_ignore_ascii_case("TasksExecuted") ||
        name.equals_ignore_ascii_case("InstantPeriod") || name.equals_ignore_ascii_case("AveragePeriod") ||
        name.equals_ignore_ascii_case("Type")) {
        throw Error(keel::format("Cannot set read-only property '{}' on timer.", name).c_str(),
                    0, 0, "timer", "", "numkit:timer:ReadOnlyProperty");
    }
    if (name.equals_ignore_ascii_case("Name")) { if (!val.isText()) throw Error("timer: 'Name' must be text."); p.name = val.toString(); return true; }
    if (name.equals_ignore_ascii_case("Tag")) { if (!val.isText()) throw Error("timer: 'Tag' must be text."); p.tag = val.toString(); return true; }
    if (name.equals_ignore_ascii_case("Period")) {
        const keel::f64 v = val.toScalar();
        if (!(v > 0.0) || !keel::is_finite(v)) throw Error("timer: 'Period' must be a positive finite scalar.", 0, 0, "timer", "", "numkit:timer:BadPeriod");
        p.period = keel::max(0.001, keel::round(v * 1000.0) * 0.001);
        return true;
    }
    if (name.equals_ignore_ascii_case("StartDelay")) {
        const keel::f64 v = val.toScalar();
        if (!(v >= 0.0) || !keel::is_finite(v)) throw Error("timer: 'StartDelay' must be a non-negative finite scalar.", 0, 0, "timer", "", "numkit:timer:BadStartDelay");
        p.startDelay = keel::round(v * 1000.0) * 0.001;
        return true;
    }
    if (name.equals_ignore_ascii_case("TasksToExecute")) {
        const keel::f64 v = val.toScalar();
        if (!(v >= 1.0) || keel::is_nan(v)) throw Error("timer: 'TasksToExecute' must be >= 1.", 0, 0, "timer", "", "numkit:timer:BadTasksToExecute");
        p.tasksToExecute = keel::is_inf(v) ? keel::Limits<keel::f64>::infinity() : keel::floor(v);
        return true;
    }
    if (name.equals_ignore_ascii_case("ExecutionMode")) {
        if (!val.isText()) throw Error("timer: 'ExecutionMode' must be text.");
        const keel::String s = val.toString();
        if (s.as_ref().equals_ignore_ascii_case("singleShot")) p.executionMode = keel::String::from("singleShot");
        else if (s.as_ref().equals_ignore_ascii_case("fixedRate")) p.executionMode = keel::String::from("fixedRate");
        else if (s.as_ref().equals_ignore_ascii_case("fixedSpacing")) p.executionMode = keel::String::from("fixedSpacing");
        else throw Error("timer: 'ExecutionMode' must be 'singleShot', 'fixedRate', or 'fixedSpacing'.");
        return true;
    }
    if (name.equals_ignore_ascii_case("BusyMode")) {
        if (!val.isText()) throw Error("timer: 'BusyMode' must be text.");
        const keel::String s = val.toString();
        if (s.as_ref().equals_ignore_ascii_case("drop")) p.busyMode = keel::String::from("drop");
        else if (s.as_ref().equals_ignore_ascii_case("queue")) p.busyMode = keel::String::from("queue");
        else if (s.as_ref().equals_ignore_ascii_case("error")) p.busyMode = keel::String::from("error");
        else throw Error("timer: 'BusyMode' must be 'drop', 'queue', or 'error'.");
        return true;
    }
    if (name.equals_ignore_ascii_case("ObjectVisibility")) {
        if (!val.isText()) throw Error("timer: 'ObjectVisibility' must be text.");
        const keel::String s = val.toString();
        if (s.as_ref().equals_ignore_ascii_case("on")) p.objectVisibility = keel::String::from("on");
        else if (s.as_ref().equals_ignore_ascii_case("off")) p.objectVisibility = keel::String::from("off");
        else throw Error("timer: 'ObjectVisibility' must be 'on' or 'off'.");
        return true;
    }
    if (name.equals_ignore_ascii_case("TimerFcn")) { validateCallbackValue(val, "TimerFcn"); p.timerFcn = val; return true; }
    if (name.equals_ignore_ascii_case("StartFcn")) { validateCallbackValue(val, "StartFcn"); p.startFcn = val; return true; }
    if (name.equals_ignore_ascii_case("StopFcn")) { validateCallbackValue(val, "StopFcn"); p.stopFcn = val; return true; }
    if (name.equals_ignore_ascii_case("ErrorFcn")) { validateCallbackValue(val, "ErrorFcn"); p.errorFcn = val; return true; }
    if (name.equals_ignore_ascii_case("UserData")) { p.userData = val; return true; }
    return false;
}

void applyTimerNameValues(TimerPayload &p, keel::ArrayRef<Value> nv)
{
    if ((nv.size() % 2u) != 0u)
        throw Error("timer: property name/value arguments must come in pairs.",
                    0, 0, "timer", "", "numkit:timer:InvalidNameValue");
    for (keel::usize i = 0u; i < nv.size(); i += 2u) {
        if (!nv[i].isText())
            throw Error("timer: property name must be text.", 0, 0, "timer", "", "numkit:timer:BadPropName");
        const keel::String pname = nv[i].toString();
        if (!setTimerProp(p, pname.as_ref(), nv[i + 1u])) {
            throw Error(keel::format("No public property '{}' exists for class 'timer'.", pname).c_str(),
                        0, 0, "timer", "", "numkit:timer:UnknownProperty");
        }
    }
}

void startTimerValue(Engine &eng, const Value &obj)
{
    if (!obj.isObject() || objects::classNameRef(obj) != "timer")
        throw Error("start: expected timer object.", 0, 0, "start", "", "numkit:timer:InvalidObject");
    const keel::usize n = objects::count(obj);
    keel::Allocator *mr = eng.allocator();
    for (keel::usize i = 0u; i < n; ++i) {
        keel::Arc<ObjectState> st = objects::stateArcAt(obj, i);
        TimerPayload *p = requireTimerPayload(st.get());
        if (p->running)
            continue;
        p->tasksExecuted = 0u;
        p->queuedTicks = 0u;
        p->instantPeriod = keel::Limits<keel::f64>::quiet_nan();
        p->totalIntervalSec = 0.0;
        p->lastFireNs = 0u;
        p->running = true;
        p->nextDueNs = keel::monotonic_ns() + keel::as<keel::u64>(p->startDelay * 1e9);
        if (!p->startFcn.isEmpty()) {
            const Value single = objects::create("timer", st, /*isHandle=*/true, mr);
            invokeTimerCallback(eng, p->startFcn, single, "StartFcn");
        }
    }
}

void stopTimerValue(Engine &eng, const Value &obj)
{
    if (!obj.isObject() || objects::classNameRef(obj) != "timer")
        throw Error("stop: expected timer object.", 0, 0, "stop", "", "numkit:timer:InvalidObject");
    const keel::usize n = objects::count(obj);
    keel::Allocator *mr = eng.allocator();
    for (keel::usize i = 0u; i < n; ++i) {
        keel::Arc<ObjectState> st = objects::stateArcAt(obj, i);
        if (!st || st->deleted || !st->native)
            continue;
        auto *p = dynamic_cast<TimerPayload *>(st->native.get());
        if (!p || !p->running)
            continue;
        p->running = false;
        p->queuedTicks = 0u;
        if (!p->stopFcn.isEmpty()) {
            const Value single = objects::create("timer", st, /*isHandle=*/true, mr);
            invokeTimerCallback(eng, p->stopFcn, single, "StopFcn");
        }
    }
}

void deleteTimerValue(Engine &eng, const Value &obj)
{
    if (!obj.isObject() || objects::classNameRef(obj) != "timer")
        return;
    TimerRegistryAttachment &reg = ensureTimerRegistry(eng);
    const keel::usize n = objects::count(obj);
    for (keel::usize i = 0u; i < n; ++i) {
        keel::Arc<ObjectState> st = objects::stateArcAt(obj, i);
        if (st)
            reg.destroyState(st.get());
    }
}

bool propMatchesFilter(const TimerPayload &p, keel::StringRef propName,
                       const Value &expected, keel::Allocator *mr)
{
    Value actual;
    if (!getTimerProp(p, propName, actual, mr))
        return false;
    if (actual.isText() && expected.isText())
        return actual.toString() == expected.toString();
    if (actual.isNumeric() && expected.isNumeric() && actual.isScalar() && expected.isScalar())
        return actual.toScalar() == expected.toScalar();
    return false;
}

Value queryTimers(Engine &eng, keel::ArrayRef<Value> args, bool includeHidden)
{
    keel::Allocator *mr = eng.allocator();
    TimerRegistryAttachment &reg = ensureTimerRegistry(eng);
    reg.pruneDeleted();

    keel::Array<keel::Arc<ObjectState>> candidates(mr);
    keel::usize filterStart = 0u;
    if (!args.empty() && args[0].isObject() && objects::classNameRef(args[0]) == "timer") {
        const keel::usize n = objects::count(args[0]);
        for (keel::usize i = 0u; i < n; ++i) {
            keel::Arc<ObjectState> st = objects::stateArcAt(args[0], i);
            if (st && !st->deleted && st->native)
                candidates.push_back(keel::move(st));
        }
        filterStart = 1u;
    } else {
        for (keel::usize i = 0u; i < reg.timers.size(); ++i) {
            if (reg.timers[i] && !reg.timers[i]->deleted && reg.timers[i]->native)
                candidates.push_back(reg.timers[i]);
        }
    }

    const keel::ArrayRef<Value> filters = args.slice(filterStart);
    if ((filters.size() % 2u) != 0u)
        throw Error("timerfind: filter arguments must be property name/value pairs.",
                    0, 0, "timerfind", "", "numkit:timer:InvalidFilter");

    keel::Array<keel::Arc<ObjectState>> matched(mr);
    for (keel::usize i = 0u; i < candidates.size(); ++i) {
        const auto *p = dynamic_cast<const TimerPayload *>(candidates[i]->native.get());
        if (!p)
            continue;
        if (!includeHidden && !p->objectVisibility.as_ref().equals_ignore_ascii_case("on"))
            continue;
        bool ok = true;
        for (keel::usize f = 0u; f < filters.size(); f += 2u) {
            if (!filters[f].isText())
                throw Error("timerfind: property name must be text.");
            const keel::String pname = filters[f].toString();
            if (!propMatchesFilter(*p, pname.as_ref(), filters[f + 1u], mr)) {
                ok = false;
                break;
            }
        }
        if (ok)
            matched.push_back(candidates[i]);
    }

    if (matched.empty())
        return objects::createArray("timer", Dims(keel::usize{0u}, keel::usize{0u}), keel::Array<keel::Arc<ObjectState>>(mr), /*isHandle=*/true, mr);
    if (matched.size() == 1u)
        return objects::create("timer", keel::move(matched[0u]), /*isHandle=*/true, mr);
    const keel::usize count = matched.size();
    return objects::createArray("timer", Dims(keel::usize{1u}, count), keel::move(matched), /*isHandle=*/true, mr);
}

void timerHandleEq(Value &self, keel::ArrayRef<Value> args, keel::usize,
                   keel::MutArrayRef<Value> outs, CallContext &ctx)
{
    const Value &lhs = (args.size() >= 2u) ? args[0] : self;
    const Value &rhs = (args.size() >= 2u) ? args[1] : (args.size() == 1u ? args[0] : Value::Empty);
    bool eq = false;
    if (lhs.isObject() && rhs.isObject() && objects::count(lhs) == 1u && objects::count(rhs) == 1u)
        eq = (objects::stateConst(lhs) == objects::stateConst(rhs));
    if (!outs.empty())
        outs[0] = Value::logicalScalar(eq, ctx.engine->allocator());
}

void timerHandleNe(Value &self, keel::ArrayRef<Value> args, keel::usize no,
                   keel::MutArrayRef<Value> outs, CallContext &ctx)
{
    timerHandleEq(self, args, no, outs, ctx);
    if (!outs.empty())
        outs[0] = Value::logicalScalar(!outs[0].toBool(), ctx.engine->allocator());
}

} // namespace

bool hasRunningTimers(const Engine &engine) noexcept
{
    const TimerRegistryAttachment *reg = findTimerRegistry(engine);
    if (!reg)
        return false;
    for (keel::usize i = 0u; i < reg->timers.size(); ++i) {
        const ObjectState *st = reg->timers[i].get();
        if (!st || st->deleted || !st->native)
            continue;
        const auto *p = dynamic_cast<const TimerPayload *>(st->native.get());
        if (p && p->running)
            return true;
    }
    return false;
}

bool pumpDueTimers(Engine &engine)
{
    TimerRegistryAttachment *reg = dynamic_cast<TimerRegistryAttachment *>(engine.findAttachment(kTimerRegistryKey));
    if (!reg || reg->timers.empty())
        return false;

    const keel::u64 checkNs = keel::monotonic_ns();
    keel::SmallArray<keel::Arc<ObjectState>, 8> due;
    for (keel::usize i = 0u; i < reg->timers.size(); ++i) {
        const keel::Arc<ObjectState> &st = reg->timers[i];
        if (!st || st->deleted || !st->native)
            continue;
        const auto *p = dynamic_cast<const TimerPayload *>(st->native.get());
        if (p && p->running && !p->inCallback && checkNs >= p->nextDueNs)
            due.push_back(st);
    }
    if (due.empty())
        return false;

    bool firedAny = false;
    keel::Allocator *mr = engine.allocator();
    for (keel::usize i = 0u; i < due.size(); ++i) {
        const keel::Arc<ObjectState> &st = due[i];
        if (!st || st->deleted || !st->native)
            continue;
        auto *p = dynamic_cast<TimerPayload *>(st->native.get());
        if (!p || !p->running || p->inCallback)
            continue;
        const keel::u64 fireNs = keel::monotonic_ns();
        if (fireNs < p->nextDueNs)
            continue;

        if (p->lastFireNs != 0u && fireNs >= p->lastFireNs) {
            p->instantPeriod = keel::as<keel::f64>(fireNs - p->lastFireNs) * 1e-9;
            p->totalIntervalSec += p->instantPeriod;
        }
        p->lastFireNs = fireNs;
        ++p->tasksExecuted;

        const bool done = (p->executionMode.as_ref() == "singleShot")
            || (keel::as<keel::f64>(p->tasksExecuted) >= p->tasksToExecute);
        const keel::u64 periodNs = keel::as<keel::u64>(p->period * 1e9);
        if (done) {
            p->running = false;
        } else if (p->executionMode.as_ref() == "fixedRate") {
            p->nextDueNs += periodNs;
            if (p->nextDueNs <= fireNs && p->busyMode.as_ref() == "drop")
                p->nextDueNs = fireNs + periodNs;
        }

        struct InCallbackGuard
        {
            TimerPayload *payload;
            ~InCallbackGuard() noexcept { payload->inCallback = false; }
        } cbGuard{p};
        p->inCallback = true;
        firedAny = true;

        const Value timerVal = objects::create("timer", st, /*isHandle=*/true, mr);
        bool failed = false;
        try {
            invokeTimerCallback(engine, p->timerFcn, timerVal, "TimerFcn");
        } catch (const Error &e) {
            if (e.identifier() == "numkit:interrupted" || e.identifier() == "numkit:ExecutionTimeout")
                throw;
            failed = true;
            p->running = false;
            if (!st->deleted && !p->errorFcn.isEmpty()) {
                try {
                    invokeTimerCallback(engine, p->errorFcn, timerVal, "ErrorFcn", e.what(), e.identifier());
                } catch (...) {}
            } else {
                lang::emitWarning(engine, "numkit:timer:CallbackError",
                                  keel::format("Error while evaluating TimerFcn for timer '{}': {}",
                                               p->name, e.what()).as_ref());
            }
        }

        if (st->deleted || !st->native)
            continue;
        if (!failed && p->running && p->executionMode.as_ref() == "fixedSpacing") {
            p->nextDueNs = keel::monotonic_ns() + periodNs;
        }
        if ((done || failed) && !p->running && !p->stopFcn.isEmpty()) {
            try {
                invokeTimerCallback(engine, p->stopFcn, timerVal, "StopFcn");
            } catch (...) {}
        }
    }
    return firedAny;
}

namespace lang {

void registerTimerClass(Engine &engine)
{
    ensureTimerRegistry(engine);
    if (engine.findClass("timer"))
        return;

    keel::Allocator *mr = engine.allocator();
    BuiltinClass cls;
    cls.name = keel::String::from("timer", mr);
    cls.isHandle = true;
    cls.superclasses.push_back(keel::String::from("handle", mr));

    static constexpr keel::StringRef kProps[] = {
        "AveragePeriod", "BusyMode", "ErrorFcn", "ExecutionMode", "InstantPeriod",
        "Name", "ObjectVisibility", "Period", "Running", "StartDelay", "StartFcn",
        "StopFcn", "Tag", "TasksExecuted", "TasksToExecute", "TimerFcn", "Type", "UserData",
    };
    for (const keel::StringRef pn : kProps)
        cls.propNames.push_back(keel::String::from(pn, mr));

    cls.construct = [](keel::ArrayRef<Value> args, CallContext &ctx) -> Value {
        Engine &eng = coreEngine(ctx);
        keel::Allocator *alloc = eng.allocator();
        TimerRegistryAttachment &reg = ensureTimerRegistry(eng);
        keel::Arc<NativePayload> nativePayload;
        if (args.size() == 1u && args[0].isObject() && objects::classNameRef(args[0]) == "timer") {
            nativePayload = requireTimerPayloadConst(objects::stateConst(args[0]))->clone(alloc);
        } else {
            auto payload = keel::make_arc_in<TimerPayload>(alloc, alloc);
            payload->name = keel::format("timer-{}", reg.nextSerial++);
            applyTimerNameValues(*payload, args);
            nativePayload = payload;
        }
        auto st = keel::make_arc_in<ObjectState>(alloc, alloc);
        st->className = keel::String::from("timer", alloc);
        st->native = keel::move(nativePayload);
        reg.timers.push_back(st);
        return objects::create("timer", keel::move(st), /*isHandle=*/true, alloc);
    };

    cls.propGet = [](const Value &self, keel::StringRef name, Value &out, CallContext &ctx) -> bool {
        return getTimerProp(*requireTimerPayloadConst(objects::stateConst(self)), name, out, ctx.engine->allocator());
    };
    cls.propSet = [](Value &self, keel::StringRef name, const Value &val, CallContext &) -> bool {
        return setTimerProp(*requireTimerPayload(objects::stateMut(self)), name, val);
    };
    cls.dispText = [](const Value &self) -> keel::String {
        const ObjectState *st = objects::stateConst(self);
        if (!st || st->deleted || !st->native) return keel::String::from("  handle to deleted timer\n");
        const auto *p = dynamic_cast<const TimerPayload *>(st->native.get());
        if (!p) return keel::String::from("  timer\n");
        return keel::format(
            "   Timer Object: {}\n\n   Timer Settings\n      ExecutionMode: {}\n             Period: {}\n           BusyMode: {}\n            Running: {}\n",
            p->name, p->executionMode, p->period, p->busyMode, p->running ? "on" : "off");
    };

    cls.methods.put(keel::String::from("start", mr), [](Value &s, keel::ArrayRef<Value>, keel::usize, keel::MutArrayRef<Value> o, CallContext &c) {
        startTimerValue(coreEngine(c), s); if (!o.empty()) o[0] = Value();
    });
    cls.methods.put(keel::String::from("stop", mr), [](Value &s, keel::ArrayRef<Value>, keel::usize, keel::MutArrayRef<Value> o, CallContext &c) {
        stopTimerValue(coreEngine(c), s); if (!o.empty()) o[0] = Value();
    });
    cls.methods.put(keel::String::from("delete", mr), [](Value &s, keel::ArrayRef<Value>, keel::usize, keel::MutArrayRef<Value> o, CallContext &c) {
        deleteTimerValue(coreEngine(c), s); if (!o.empty()) o[0] = Value();
    });
    cls.methods.put(keel::String::from("isvalid", mr), [](Value &s, keel::ArrayRef<Value>, keel::usize, keel::MutArrayRef<Value> o, CallContext &c) {
        if (!o.empty()) o[0] = coreEngine(c).isValidHandleObject(s);
    });
    cls.methods.put(keel::String::from("eq", mr), &timerHandleEq);
    cls.methods.put(keel::String::from("ne", mr), &timerHandleNe);
    cls.ops.put(keel::String::from("eq", mr), &timerHandleEq);
    cls.ops.put(keel::String::from("ne", mr), &timerHandleNe);

    engine.registerClass(keel::move(cls));

    engine.registerFunction("start", [](keel::ArrayRef<Value> a, keel::usize, keel::MutArrayRef<Value> o, CallContext &c) {
        argcheck::checkNargin(a.size(), 1u, 1u, "start"); startTimerValue(coreEngine(c), a[0]); if (!o.empty()) o[0] = Value();
    });
    engine.registerFunction("stop", [](keel::ArrayRef<Value> a, keel::usize, keel::MutArrayRef<Value> o, CallContext &c) {
        argcheck::checkNargin(a.size(), 1u, 1u, "stop"); stopTimerValue(coreEngine(c), a[0]); if (!o.empty()) o[0] = Value();
    });
    engine.registerFunction("timerfind", [](keel::ArrayRef<Value> a, keel::usize, keel::MutArrayRef<Value> o, CallContext &c) {
        if (!o.empty()) o[0] = queryTimers(coreEngine(c), a, false);
    });
    engine.registerFunction("timerfindall", [](keel::ArrayRef<Value> a, keel::usize, keel::MutArrayRef<Value> o, CallContext &c) {
        if (!o.empty()) o[0] = queryTimers(coreEngine(c), a, true);
    });
}

} // namespace lang
} // namespace numkit::m_lang
