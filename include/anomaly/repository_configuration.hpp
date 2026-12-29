#pragma once

#include "anomaly/repository_index.hpp"
#include <abc/repository_configuration.hpp>

namespace anomaly {

using abc::RepositoryMirrorPolicy;
using abc::RepositoryWithdrawalPolicy;
using abc::RepositoryDowngradePolicy;
using abc::RepositoryFreshnessConfiguration;
using abc::RepositoryTrustKeyConfiguration;
using abc::RepositorySourceConfiguration;
using abc::RepositoryConfiguration;
using abc::RepositoryConfigurationDiagnostic;
using abc::RepositoryConfigurationResult;
using abc::kRepositoryConfigurationSchemaVersion;
using abc::kMaximumRepositoryConfigurationBytes;
using abc::ParseRepositoryConfiguration;
using abc::LoadRepositoryConfiguration;
using abc::RepositoryConfigurationSchemaJson;
using abc::RepositoryMirrorPolicyName;
using abc::RepositoryWithdrawalPolicyName;
using abc::RepositoryDowngradePolicyName;

}  // namespace anomaly
