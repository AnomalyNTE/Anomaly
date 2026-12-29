#pragma once
#include <abc/ue5/pak_mod_runtime.hpp>
#include "anomaly/structured_logger.hpp"
#include "anomaly/ue5_pak.hpp"
#include "anomaly/pak_mod_policy.hpp"
namespace anomaly {
using abc::ue5::kPakModRuntimeServiceId;
using abc::ue5::kPakModConfigName;
using abc::ue5::kPakModStatusName;
using abc::ue5::PakModState;
using abc::ue5::PakModEntrySnapshot;
using abc::ue5::PakModInspectionContext;
using abc::ue5::PakModMountOutcome;
using abc::ue5::PakModPrimeOutcome;
using abc::ue5::PakModRuntimeOptions;
class PakModRuntime final : public abc::ue5::PakModRuntime {
public:
    explicit PakModRuntime(PakModRuntimeOptions options)
        : abc::ue5::PakModRuntime(Configure(std::move(options))) {}
private:
    static PakModRuntimeOptions Configure(PakModRuntimeOptions options) {
        options.catalog_policy = ProductPakModPolicy();

        return options;
    }
};
}
