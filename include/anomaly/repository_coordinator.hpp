#pragma once

#include "anomaly/plugin_list.hpp"
#include "anomaly/plugin_repository_config.hpp"
#include <abc/repository_coordinator.hpp>

namespace anomaly {

using abc::RepositoryCoordinatorState;
using abc::RepositoryOperationKind;
using abc::RepositoryOperationState;
using abc::RepositoryPluginView;
using abc::RepositoryOperationView;
using abc::RepositoryCoordinatorSnapshot;
using abc::RepositoryOperationSubmission;
using abc::RepositoryCoordinatorOptions;
using abc::RepositoryCoordinator;
using abc::RepositoryCoordinatorStateName;
using abc::RepositoryOperationStateName;
using abc::SerializeRepositoryCoordinatorSnapshotJson;

}  // namespace anomaly
