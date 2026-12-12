#pragma once

#include "unreal.hpp"
#include <span>

namespace teleport_camera {

// The scene capture stays alive with capture disabled while the frame is on
// screen. Its TextureTarget property keeps the render target visible to GC.
struct AerialFrame {
    SavedObject actor{};
    Handle component{}, target{}, cloud_owner{};
    float still{}, clouds{};
    Color tint{0, 0, 0, 0};
    std::uint64_t last_opaque{};
    bool failed{};

    template<class T>
    bool Set(Game& game, Ref capture, const char* field, const char* kind, const Bound& setter, T value) {
        // A reflected UE bool can share a byte with other flags.
        std::array<std::uint8_t, sizeof(T)> before{};
        if (!game.Member(capture, field, kind, before)) return false;
        std::wstring wide(field, field + std::strlen(field));
        const auto length = static_cast<int>(wide.size()) + 1;
        StringToName name{{reinterpret_cast<Object>(wide.c_str()), length, length}};
        if (!game.Invoke(game.strings, game.to_name, name) || !name.ReturnValue) return false;
        SetProperty<T> p{capture.address, name.ReturnValue, value};
        return game.Invoke(game.system, setter, p);
    }

    bool Start(Game& game, Ref controller, Vector position, Vector rotation, int w, int h) {
        Transform pose;
        if (!game.TransformAt(position, rotation, pose) ||
            !game.Spawn(actor, controller, game.capture_class, pose)) return false;
        const auto capture = game.Child(game.Resolve(actor.handle), "CaptureComponent2D", "SceneCaptureComponent2D");
        if (!capture) return false;
        component = capture.handle;
        Target params{controller.address, w, h};
        if (!game.Invoke(game.render_lib, game.create, params)) return false;
        const auto texture = game.Reference(params.ReturnValue);
        if (!game.IsA(texture, "TextureRenderTarget2D")) return false;
        target = texture.handle;
        Object bound{};
        std::uint8_t source{};
        // SceneCapture2D defaults to a 90-degree horizontal field of view.
        return Set(game, capture, "CaptureSource", "ByteProperty", game.set_byte, std::uint8_t{2}) &&
            Set(game, capture, "bAlwaysPersistRenderingState", "BoolProperty", game.set_bool, true) &&
            Set(game, capture, "TextureTarget", "ObjectProperty", game.set_object, texture.address) &&
            game.Member(capture, "TextureTarget", "ObjectProperty", bound) && bound == texture.address &&
            game.Member(capture, "CaptureSource", "ByteProperty", source) && source == 2;
    }

    void PrepareClouds(Game& game, Ref controller, Ref camera, std::span<const std::uint8_t> png) {
        // GameUpdate shares the plugin mutex with Present. A synchronous GPU
        // readback here can wait for Present while Present waits for us.
        GameInstance args{controller.address};
        if (png.empty() || !game.Invoke(game.gameplay, game.get_instance, args)) return;
        const auto instance = game.Reference(args.ReturnValue);
        if (!game.IsA(instance, "HTGameInstance")) return;
        const auto sky = game.Actor(instance, game.get_sky);
        bool rain{}, day{};
        float coverage{};
        if (!game.IsA(sky, "UltraDynamicSkyBaseHT") ||
            !game.Invoke(sky, game.raining, rain) || rain ||
            !game.Invoke(sky, game.cloud_coverage, coverage) || !(coverage < 0.8f) ||
            !game.Invoke(sky, game.daytime, day)) return;
        // The overhead camera survives the dissolve and first dive. Its hidden
        // billboard retains Sprite through GC even after the capture is retired.
        Transform identity;
        if (!camera || !game.billboard_class || !game.set_hidden.function || !game.set_sprite.function ||
            !game.add_component.function || !game.TransformAt({}, {}, identity)) return;
        AddComponent add{game.billboard_class.address, false, {}, identity};
        if (!game.Invoke(camera, game.add_component, add)) return;
        const auto owner = game.Reference(add.ReturnValue);
        HiddenInGame hidden{true, false};
        if (!game.IsA(owner, "BillboardComponent") || !game.Invoke(owner, game.set_hidden, hidden)) return;
        const auto length = static_cast<int>(png.size());
        ImportTexture data{controller.address, {reinterpret_cast<Object>(png.data()), length, length}};
        if (!game.Invoke(game.render_lib, game.import, data)) return;
        const auto texture = game.Reference(data.ReturnValue);
        if (!game.IsA(texture, "Texture2D") || !game.Invoke(owner, game.set_sprite, data.ReturnValue) ||
            game.Child(owner, "Sprite", "Texture2D").address != texture.address) return;
        cloud_owner = owner.handle;
        tint = day ? Color{0.65f, 0.63f, 0.74f, 0.45f} : Color{0.035f, 0.055f, 0.10f, 1.f};
    }

    bool Freeze(Game& game) {
        const auto capture = game.Resolve(component);
        return capture && Set(game, capture, "bCaptureEveryFrame", "BoolProperty", game.set_bool, false);
    }

    bool ReleaseTarget(Game& game) {
        // The capture component owns the transient texture. Let UE retire it
        // with its owner instead of forcing resource release during GameUpdate.
        if (!game.Destroy(actor)) return false;
        target = component = {};
        still = 0.f;
        return true;
    }

    bool Release(Game& game) {
        if (!ReleaseTarget(game)) return false;
        *this = {};
        return true;
    }

    void Fade(double dt, bool in) {
        still = Approach(still, in ? 1.f : 0.f, std::min(0.05, dt) * (in ? 2.5 : 1. / 0.45));
        clouds = Approach(clouds, in ? 1.f : 0.f, dt * (in ? 1.25 : 1.));
    }

    bool Draw(Game& game, Ref hud, int w, int h, double time, std::uint64_t frame) {
        const auto canvas = game.Child(hud, "Canvas", "Canvas");
        if (!canvas) return false;
        const Point size{double(w), double(h)};
        auto layer = [&](Object texture, Color color, std::uint8_t mode,
                         Point uv = {}, Point scale = {1., 1.}) {
            DrawTexture p{texture, {}, size, uv, scale, color, mode};
            return game.Invoke(canvas, game.draw, p);
        };
        if (still > 0.002f) {
            const auto image = game.Resolve(target);
            if (!image) return false;
            if (still >= 0.998f) {
                if (!layer(image.address, {1.23f, 1.11f, 1.045f, 1.f}, 0)) return false;
                last_opaque = frame;
            } else {
                const float factor = std::max(0.f, 1.f - still * 2.2f);
                if (!layer(0, {factor, factor, factor, 1.f}, 4) ||
                    !layer(image.address, {still * 1.23f, still * 1.11f, still * 1.045f, 1.f}, 3)) return false;
            }
        }
        const float opacity = clouds * tint.a;
        if (opacity <= 0.002f) return true;
        const auto noise = game.Child(game.Resolve(cloud_owner), "Sprite", "Texture2D");
        if (!noise) return true;
        Rect wash{{tint.r * 0.612f, tint.g * 0.612f, tint.b * 0.832f, opacity * 0.05f},
                  0, 0, float(w), float(h)};
        if (!game.Invoke(hud, game.rect, wash)) return false;
        const double aspect = size.y / size.x;
        return layer(noise.address, {tint.r, tint.g, tint.b, opacity * 0.3f}, 2,
                     {time * 0.006, time * 0.002}, {1.7, aspect * 1.7}) &&
            layer(noise.address, {tint.r, tint.g, tint.b, opacity * 0.55f}, 2,
                  {0.37 + time * 0.012, 0.61 + time * 0.005}, {1., aspect});
    }
};

} // namespace teleport_camera
