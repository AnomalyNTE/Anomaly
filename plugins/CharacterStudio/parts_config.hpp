#pragma once
#include "studio.hpp"
#include <anomaly/sdk/config_save_queue.hpp>
#include <iomanip>
#include <sstream>

namespace character_studio {
class PartsConfig {
public:
    ~PartsConfig() {
        if (schema_.id) config_->unregister_schema(config_->user, schema_);
    }
    bool Initialize(const AnomalyHostApiV1* host) {
        using namespace anomaly::sdk;
        config_ = Host(host).Query<AnomalyConfigServiceV1>(ANOMALY_CONFIG_SERVICE_V1_ID).get();
        const auto* json = Host(host).Query<AnomalyJsonServiceV1>(ANOMALY_JSON_SERVICE_V1_ID).get();
        // FollowConfig has validated both service tables during Start.
        if (!config_ || !json || !json->object_size || !json->object_key_at) return false;
        if (!Succeeded(config_->register_schema(config_->user, StringView(Id), 1,
                {reinterpret_cast<const std::uint8_t*>(Schema.data()), Schema.size()}, &schema_)))
            return false;
        queue_.Bind(host, config_, Id, 1);
        json_ = json;
        return true;
    }
    bool LoadDefaults() noexcept {
        defaults.clear();
        try {
            return ReadDefaults();
        } catch (...) {
            return false;
        }
    }
    bool Save(const std::string& key, parts_ipc::PartMode mode) {
        if (key.size() >= 512) return false;
        auto next = defaults;
        if (mode == parts_ipc::PartMode::automatic) next.erase(key);
        else next[key] = mode == parts_ipc::PartMode::show;
        if (next == defaults) return true;
        std::ostringstream document;
        document << '{';
        for (auto it = next.begin(); it != next.end(); ++it) {
            if (it != next.begin()) document << ',';
            document << std::quoted(it->first) << (it->second ? ":true" : ":false");
        }
        document << '}';
        const auto text = document.str();
        if (next.size() > 2048 || text.size() > 1024 * 1024 || !queue_.Queue(text)) return false;
        defaults.swap(next);
        return true;
    }
    bool Flush() { return queue_.Flush(); }
    std::map<std::string, bool> defaults;
private:
    bool ReadDefaults() {
        using namespace anomaly::sdk;
        const auto* json = json_;
        std::vector<std::uint8_t> bytes(1024 * 1024);
        std::size_t size = bytes.size();
        std::uint32_t version{};
        const auto status = config_->read(config_->user, StringView(Id), &version,
                                         {bytes.data(), bytes.size()}, &size);
        if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) return true;
        if (!Succeeded(status) || version != 1 || size > bytes.size()) return false;
        struct Node {
            const AnomalyJsonServiceV1* json;
            Handle handle{};
            ~Node() { if (handle.id) json->release(json->user, handle); }
        } root{json};
        std::size_t count{};
        const std::string_view document(reinterpret_cast<const char*>(bytes.data()), size);
        if (!Succeeded(json->parse(json->user, StringView(document), &root.handle)) ||
            !Succeeded(json->object_size(json->user, root.handle, &count)) || count > 2048) return false;
        std::map<std::string, bool> parsed;
        for (std::size_t i = 0; i < count; ++i) {
            std::array<char, 512> key{};
            std::size_t length = key.size();
            Node value{json};
            std::int32_t visible{};
            if (!Succeeded(json->object_key_at(json->user, root.handle, i, key.data(), &length)) ||
                !Succeeded(json->object_find(json->user, root.handle, StringView(key.data()), &value.handle)) ||
                !Succeeded(json->boolean_value(json->user, value.handle, &visible))) return false;
            if (!parsed.emplace(key.data(), visible != 0).second) return false;
        }
        defaults.swap(parsed);
        return true;
    }
    const AnomalyJsonServiceV1* json_{};
    inline static constexpr std::string_view Id = "character-studio.parts";
    inline static constexpr std::string_view Schema =
        R"({"type":"object","maxProperties":2048,"additionalProperties":{"type":"boolean"}})";
    const AnomalyConfigServiceV1* config_{};
    Handle schema_{};
    anomaly::sdk::ConfigSaveQueue queue_;
};
} // namespace character_studio
