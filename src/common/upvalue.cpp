// src/common/upvalue.cpp
// UpvaluePayload read/write backed by numkit::Environment.
#include "common/upvalue.hpp"
#include <numkit/engine/spi/environment.hpp>

namespace numkit::m_lang {

Value UpvaluePayload::read() const
{
    if (globalEnv) {
        if (Value *gv = globalEnv->get(backingName))
            return *gv;
        return Value::Empty;
    }
    if (persistentBucket) {
        if (const Value *pv = persistentBucket->get(backingName))
            return *pv;
        return Value::Empty;
    }
    return value;
}

void UpvaluePayload::write(Value v)
{
    if (globalEnv) {
        if (v.isDeleted() || v.isUnset())
            globalEnv->remove(backingName);
        else
            globalEnv->set(backingName, keel::move(v));
        return;
    }
    if (persistentBucket) {
        if (v.isDeleted() || v.isUnset())
            persistentBucket->remove(backingName);
        else
            persistentBucket->put(backingName.clone(), keel::move(v));
        return;
    }
    value = keel::move(v);
}

} // namespace numkit::m_lang
