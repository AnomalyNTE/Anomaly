#pragma once
#include "follow.hpp"
#include "../common/config_save_queue.hpp"
#include <charconv>

namespace character_studio {
inline bool Valid(const FollowSettings& settings) {
    return std::isfinite(settings.distance) && settings.distance >= 50 && settings.distance <= 2000 &&
        std::isfinite(settings.spacing) && settings.spacing >= 50 && settings.spacing <= 1000 &&
        settings.formation < Formation::count;
}
class FollowConfig {
public:
    ~FollowConfig() {
        if (schema_.id) config_->unregister_schema(config_->user, schema_);
    }
    bool Load(const AnomalyHostApiV1* host, FollowSettings& settings) {
        const auto config = anomaly::sdk::Host(host).Query<AnomalyConfigServiceV1>(
            ANOMALY_CONFIG_SERVICE_V1_ID);
        const auto json = anomaly::sdk::Host(host).Query<AnomalyJsonServiceV1>(
            ANOMALY_JSON_SERVICE_V1_ID);
        if (!config || config->struct_size < sizeof(*config.get()) ||
            !config->register_schema || !config->unregister_schema || !config->read ||
            !config->write_atomic || !json || json->struct_size < sizeof(*json.get()) ||
            !json->parse || !json->release || !json->object_find || !json->boolean_value ||
            !json->number_value) return false;
        config_ = config.get();
        if (!anomaly::sdk::Succeeded(config_->register_schema(config_->user,
                anomaly::sdk::StringView(Id), 1,
                {reinterpret_cast<const std::uint8_t*>(Schema.data()), Schema.size()}, &schema_)))
            return false;
        save_.Bind(host, config_, Id, 1);
        std::array<char, 256> buffer{};
        std::size_t size = buffer.size();
        std::uint32_t version{};
        const auto read = config_->read(config_->user, anomaly::sdk::StringView(Id), &version,
            {reinterpret_cast<std::uint8_t*>(buffer.data()), buffer.size()}, &size);
        if (read.code == ANOMALY_STATUS_V1_NOT_FOUND) return true;
        if (!anomaly::sdk::Succeeded(read) || version != 1 || size > buffer.size()) return false;
        struct Node {
            const AnomalyJsonServiceV1* json;
            Handle handle{};
            ~Node() { if (handle.id) json->release(json->user, handle); }
        } root{json.get()};
        if (!anomaly::sdk::Succeeded(json->parse(json->user,
                anomaly::sdk::StringView(std::string_view(buffer.data(), size)), &root.handle)))
            return false;
        const auto member = [&](std::string_view key, auto read_value, bool optional = false) {
            Node child{json.get()};
            const auto status = json->object_find(json->user, root.handle,
                       anomaly::sdk::StringView(key), &child.handle);
            if (optional && status.code == ANOMALY_STATUS_V1_NOT_FOUND) return true;
            return anomaly::sdk::Succeeded(status) && read_value(child.handle);
        };
        FollowSettings loaded;
        std::int32_t enabled{};
        if (!member("enabled", [&](Handle h) {
                return anomaly::sdk::Succeeded(json->boolean_value(json->user, h, &enabled));
            }) || !member("distance", [&](Handle h) {
                return anomaly::sdk::Succeeded(json->number_value(json->user, h, &loaded.distance));
            }) || !member("spacing", [&](Handle h) {
                return anomaly::sdk::Succeeded(json->number_value(json->user, h, &loaded.spacing));
            })) return false;
        loaded.enabled = enabled != 0;
        double formation{};
        std::int32_t look = 1;
        if (!member("formation", [&](Handle h) {
                return anomaly::sdk::Succeeded(json->number_value(json->user, h, &formation));
            }, true) || !member("look_at_player", [&](Handle h) {
                return anomaly::sdk::Succeeded(json->boolean_value(json->user, h, &look));
            }, true) || !std::isfinite(formation) || formation < 0 ||
            formation >= static_cast<std::uint32_t>(Formation::count) || std::trunc(formation) != formation)
            return false;
        loaded.formation = static_cast<Formation>(static_cast<std::uint32_t>(formation));
        loaded.look_at_player = look != 0;
        if (!Valid(loaded)) return false;
        settings = loaded;
        return true;
    }
    bool Save(const FollowSettings& settings) {
        if (!Valid(settings)) return false;
        const auto number = [](double value) {
            std::array<char, 32> text{};
            const auto result = std::to_chars(text.data(), text.data() + text.size(), value);
            return std::string(text.data(), result.ptr);
        };
        return save_.Queue(std::string("{\"enabled\":") + (settings.enabled ? "true" : "false") +
            ",\"distance\":" + number(settings.distance) +
            ",\"spacing\":" + number(settings.spacing) +
            ",\"formation\":" + std::to_string(static_cast<std::uint32_t>(settings.formation)) +
            ",\"look_at_player\":" + (settings.look_at_player ? "true" : "false") + "}");
    }
    bool Flush() { return save_.Flush(); }
private:
    inline static constexpr std::string_view Id = "character-studio.follow";
    inline static constexpr std::string_view Schema = R"({
        "type":"object","additionalProperties":false,
        "required":["enabled","distance","spacing"],
        "properties":{"enabled":{"type":"boolean"},
            "distance":{"type":"number","minimum":50,"maximum":2000},
            "spacing":{"type":"number","minimum":50,"maximum":1000},
            "formation":{"type":"integer","minimum":0,"maximum":21},
            "look_at_player":{"type":"boolean"}}
    })";
    const AnomalyConfigServiceV1* config_{};
    Handle schema_{};
    anomaly::plugins::ConfigSaveQueue save_;
};
} // namespace character_studio
