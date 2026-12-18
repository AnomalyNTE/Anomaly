#pragma once
#include "anomaly/build_profile.hpp"
#include "anomaly/hook_manager.hpp"
#include "anomaly/pattern_service.hpp"
#include "anomaly/signature_updater.hpp"
#include <utility>
#include <abc/ue5/symbol_resolver.hpp>
namespace anomaly {
using abc::ue5::SymbolMemoryRegion;
using abc::ue5::SymbolMemory;
using abc::ue5::LiveSymbolMemory;
using abc::ue5::SelectProfileLayout;
using abc::ue5::SymbolValidationResult;
using abc::ue5::SymbolValidatorRegistry;
using abc::ue5::SymbolResolutionState;
using abc::ue5::ResolvedSymbol;
using abc::ue5::FeatureResolution;
using abc::ue5::ProfileResolutionState;
using abc::ue5::ProfileResolutionSnapshot;
using abc::ue5::FeatureValidationResult;
using abc::ue5::SymbolResolverOptions;
void RegisterNteSymbolLayoutValidators(abc::ue5::FeatureLayoutValidatorRegistry&);
class FeatureLayoutValidatorRegistry final : public abc::ue5::FeatureLayoutValidatorRegistry {
public:
    FeatureLayoutValidatorRegistry() { RegisterNteSymbolLayoutValidators(*this); }
};
// Product defaults add only native feature contracts; the resolver itself is shared.
class SymbolResolver final {
public:
    SymbolResolver(std::shared_ptr<const SymbolMemory> memory,
        SymbolValidatorRegistry validators = {}, SymbolResolverOptions options = {},
        FeatureLayoutValidatorRegistry feature_validators = {})
        : resolver_(std::move(memory),std::move(validators),std::move(options),std::move(feature_validators)) {}
    [[nodiscard]] ProfileResolutionSnapshot Resolve(const BuildFingerprint& fingerprint,
        const BuildProfile* profile,std::stop_token stop={}) const { return resolver_.Resolve(fingerprint,profile,stop); }
    [[nodiscard]] bool RevalidateDeferredCandidates(const BuildProfile& profile,
        ProfileResolutionSnapshot& snapshot) const { return resolver_.RevalidateDeferredCandidates(profile,snapshot); }
private:
    abc::ue5::SymbolResolver resolver_;
};
}
