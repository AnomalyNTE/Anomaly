#pragma once

#include "anomaly/repository_configuration.hpp"
#include <abc/repository_policy.hpp>

namespace anomaly {

using abc::RepositoryIndexFreshness;
using abc::RepositoryPolicyError;
using abc::RepositoryAcceptedIndex;
using abc::RepositoryPolicyResult;
using abc::RepositoryIndexPolicyOptions;
using abc::RepositoryIndexPolicy;
using abc::kRepositoryCacheSchemaVersion;
using abc::kMaximumRepositoryCacheBytes;
using abc::RepositoryIndexFreshnessName;
using abc::RepositoryPolicyErrorName;

}  // namespace anomaly
