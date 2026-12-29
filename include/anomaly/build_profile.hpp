#pragma once
#include "anomaly/ue5_network_deserializer.hpp"
#include <utility>
#include <abc/ue5/build_profile.hpp>
namespace anomaly {
using abc::ue5::kBuildProfileSchemaVersion;
using abc::ue5::kMaximumBuildProfileBytes;
using abc::ue5::BuildFingerprint;
using abc::ue5::ProfileResolveKind;
using abc::ue5::ProfileResolveRule;
using abc::ue5::ProfileSymbol;
using abc::ue5::ProfileLayoutCandidate;
using abc::ue5::ProfileNetworkCaptureBoundary;
using abc::ue5::ProfileNetworkProtocol;
using abc::ue5::BuildProfile;
using abc::ue5::ProfileDiagnostic;
using abc::ue5::BuildProfileParseResult;
using abc::ue5::FingerprintPeFile;
using abc::ue5::ParseBuildProfile;
using abc::ue5::LoadBuildProfile;
using abc::ue5::BuildProfileSchemaJson;
using abc::ue5::BuildProfileCatalogSnapshot;
using abc::ue5::BuildProfileCatalogLayer;
using abc::ue5::BuildProfileCatalog;
}
