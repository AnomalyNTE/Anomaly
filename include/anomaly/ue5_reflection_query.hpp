#pragma once
#include <abc/ue5/reflection_query.hpp>
#include "anomaly/symbol_resolver.hpp"
namespace anomaly {
struct Ue5ReflectionQueryOptions final {
    std::size_t maximum_results{256};
    std::size_t maximum_objects_per_request{262144};
};
struct Ue5ReflectionQueryContext final {
    const BuildProfile& profile;
    const ProfileResolutionSnapshot& resolution;
    const SymbolMemory& memory;
    Ue5ReflectionQueryOptions options{};
};
inline std::string ExecuteUe5ReflectionQuery(const Ue5ReflectionQueryContext& context, std::string_view request) noexcept {
    abc::ue5::Ue5ReflectionQueryOptions options{context.options.maximum_results,context.options.maximum_objects_per_request,abc::ue5::Ue5FTextReadPolicy::LegacyName32,true,false};
    return abc::ue5::ExecuteUe5ReflectionQuery({context.profile,context.resolution,context.memory,options},request);
}
}
