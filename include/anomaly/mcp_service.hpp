#pragma once
#include "anomaly/plugin_scope.hpp"
#include "anomaly/sdk/services/mcp.h"
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace anomaly {
class McpService final {
public:
    using Dispatcher = std::function<bool(const std::shared_ptr<PluginScope>&,std::uint32_t,std::function<void()>)>;
    using Callback = std::function<void(AnomalyGenerationHandleV1,std::string_view)>;
    explicit McpService(Dispatcher dispatcher);
    ~McpService();
    McpService(const McpService&) = delete;
    McpService& operator=(const McpService&) = delete;
    [[nodiscard]] bool Start() noexcept;
    void Stop() noexcept;
    [[nodiscard]] AnomalyStatusV1 Register(const std::shared_ptr<PluginScope>& scope,const AnomalyMcpToolSpecV1& spec,Callback callback,AnomalyGenerationHandleV1* handle);
    [[nodiscard]] AnomalyStatusV1 Release(const std::shared_ptr<PluginScope>& scope,AnomalyGenerationHandleV1 handle);
    [[nodiscard]] AnomalyStatusV1 Complete(const std::shared_ptr<PluginScope>& scope,AnomalyGenerationHandleV1 request,std::string_view result_json);
    [[nodiscard]] AnomalyStatusV1 RequestActive(const std::shared_ptr<PluginScope>& scope,AnomalyGenerationHandleV1 request,std::int32_t* active) const;
    [[nodiscard]] std::size_t ToolCount() const;
    [[nodiscard]] std::string Endpoint() const;
private:
    class Impl;
    std::shared_ptr<Impl> impl_;
};
}
