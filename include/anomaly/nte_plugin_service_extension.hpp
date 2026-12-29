#pragma once

#include "anomaly/ue5_plugin_service_extension.hpp"
#include "anomaly/nte_esc_menu_button.hpp"
#include "anomaly/sdk/services/nte.h"

#include <span>

namespace anomaly {

struct NteEscMenuButtonRegistry;

class NtePluginServiceExtension final : public Ue5PluginServiceExtension {
public:
    explicit NtePluginServiceExtension(std::shared_ptr<abc::ResourceLedger> ledger = {});
    ~NtePluginServiceExtension() override;
    std::shared_ptr<void> CreatePluginContext(const abc::PluginExtensionOwner&) override;
    abc::abi::StatusV1 QueryService(void*, std::string_view, std::uint32_t,
        const void**) noexcept override;
    std::vector<abc::PluginExtensionServiceView> Services() const override;
    std::string_view ResourceDiagnosticName(abc::PluginResourceKind kind) const noexcept override {
        return kind == abc::PluginResourceKind::MenuItem ? "nteEscMenuButtons" : std::string_view{};
    }

    void SetNteEscMenuHostAction(std::function<void()> action) noexcept;
    [[nodiscard]] bool InstallDefaultNteEscMenuButton(std::span<const std::uint8_t> png_bytes) noexcept;
    [[nodiscard]] AnomalyStatusV1 RegisterNteEscMenuButton(
        const std::shared_ptr<abc::PluginScope>& scope, const AnomalyNteEscMenuButtonSpecV1* spec,
        AnomalyNteEscMenuButtonCallbackV1 callback, void* callback_user,
        AnomalyGenerationHandleV1* handle, const abc::PluginExtensionOwner* owner = nullptr) noexcept;
    [[nodiscard]] AnomalyStatusV1 UnregisterNteEscMenuButton(
        const std::shared_ptr<abc::PluginScope>& scope, AnomalyGenerationHandleV1 handle) noexcept;
    [[nodiscard]] AnomalyStatusV1 InvokeNteEscMenuButton(AnomalyGenerationHandleV1 handle) noexcept;
    [[nodiscard]] std::vector<NteEscMenuButtonSnapshot> NteEscMenuButtons() const;

private:
    std::shared_ptr<abc::ResourceLedger> lifecycle_ledger_;
    std::shared_ptr<NteEscMenuButtonRegistry> nte_esc_menu_buttons_;
    std::shared_ptr<abc::PluginScope> host_nte_esc_menu_scope_;
    AnomalyGenerationHandleV1 host_nte_esc_menu_button_{};
};

}  // namespace anomaly
