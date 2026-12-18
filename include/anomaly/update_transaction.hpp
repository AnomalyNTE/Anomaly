#pragma once

#include "anomaly/repository_index.hpp"
#include "anomaly/build_profile.hpp"
#include <abc/update_transaction.hpp>
#include <utility>

namespace anomaly {

using abc::UpdateTransactionError;
using abc::UpdateTransactionResult;

struct UpdateTransactionOptions {
    std::filesystem::path runtime_root;
    std::filesystem::path plugin_directory{L"plugins"};
    std::filesystem::path managed_profile_directory{L"state/profiles/managed"};
    std::filesystem::path staging_directory{L"state/update-staging"};
    std::filesystem::path rollback_directory{L"state/update-rollback"};
    std::filesystem::path journal_file{L"state/update-transaction.json"};
};

class RepositoryUpdateTransaction final {
public:
    RepositoryUpdateTransaction(UpdateTransactionOptions options, const RepositoryTrustStore& trust)
        : shared_(Configure(std::move(options)), trust) {}

    [[nodiscard]] UpdateTransactionResult RecoverInterrupted() { return shared_.RecoverInterrupted(); }
    [[nodiscard]] UpdateTransactionResult InstallPlugin(
        const RepositoryArtifact& artifact, const std::filesystem::path& bundle) {
        return shared_.InstallPlugin(artifact, bundle);
    }
    [[nodiscard]] UpdateTransactionResult RollbackPlugin(std::string_view id) {
        return shared_.RollbackPlugin(id);
    }
    [[nodiscard]] UpdateTransactionResult InstallNteProfile(
        const RepositoryArtifact& artifact, const std::filesystem::path& json) {
        return shared_.InstallProfile(artifact, json);
    }
    [[nodiscard]] UpdateTransactionResult RollbackNteProfile(std::string_view game) {
        return shared_.RollbackProfile(game);
    }

private:
    static abc::UpdateTransactionOptions Configure(UpdateTransactionOptions options) {
        abc::UpdateTransactionOptions result;
        result.runtime_root = std::move(options.runtime_root);
        result.plugin_directory = std::move(options.plugin_directory);
        result.staging_directory = std::move(options.staging_directory);
        result.rollback_directory = std::move(options.rollback_directory);
        result.journal_file = std::move(options.journal_file);
        result.managed_profile_directory = std::move(options.managed_profile_directory);
        result.maximum_profile_bytes = kMaximumBuildProfileBytes;
        result.profile_destination_id = ABC_BRAND_GAME_ID;
        result.profile_validator = [](
            std::string_view text, const std::filesystem::path& source, std::string_view id) {
            const auto parsed = ParseBuildProfile(text, source);
            static_cast<void>(id);
            return parsed.Ok() && parsed.profile->game == ABC_BRAND_GAME_ID;
        };
        return result;
    }

    abc::RepositoryUpdateTransaction shared_;
};

}  // namespace anomaly
