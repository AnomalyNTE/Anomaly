#pragma once

#include "anomaly/dispatcher.hpp"
#include <abc/runtime_dispatchers.hpp>

namespace anomaly {

using abc::ExecutionDomain;
using abc::InvocationTimeoutPolicy;
using abc::ExecutionDomainName;
using abc::IsPumpedDomain;
using abc::DomainTaskHandle;
using abc::RuntimeDispatchersOptions;
using abc::RuntimeDispatchers;

}  // namespace anomaly
