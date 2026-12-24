#pragma once
#include <anomaly/sdk/localization.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace creative_mode {
enum class AssetCategory : std::uint32_t { All, Shapes, Furniture, Roads, Vehicles, Buildings, Nature, Props };
struct AssetName { std::string label; AssetCategory category{AssetCategory::Props}; };
class CatalogNames {
public:
    explicit CatalogNames(const anomaly::sdk::Localizer& localizer) : localizer_(localizer) {
        using C = AssetCategory;
        terms_.push_back({"cube",localizer.Text("primitive.cube","Cube"),C::Shapes});
        terms_.push_back({"sphere",localizer.Text("primitive.sphere","Sphere"),C::Shapes});
        terms_.push_back({"cylinder",localizer.Text("primitive.cylinder","Cylinder"),C::Shapes});
        terms_.push_back({"cone",localizer.Text("primitive.cone","Cone"),C::Shapes});
        terms_.push_back({"plane",localizer.Text("asset.plane","Plane"),C::Shapes});
        terms_.push_back({"chair",localizer.Text("asset.chair","Chair"),C::Furniture});
        terms_.push_back({"loungechair",localizer.Text("asset.lounge","Lounge chair"),C::Furniture});
        terms_.push_back({"lounge",localizer.Text("asset.lounge","Lounge chair"),C::Furniture});
        terms_.push_back({"lounger",localizer.Text("asset.lounge","Lounge chair"),C::Furniture});
        terms_.push_back({"hammock",localizer.Text("asset.lounge","Lounge chair"),C::Furniture});
        terms_.push_back({"sofa",localizer.Text("asset.sofa","Sofa"),C::Furniture});
        terms_.push_back({"couch",localizer.Text("asset.sofa","Sofa"),C::Furniture});
        terms_.push_back({"table",localizer.Text("asset.table","Table"),C::Furniture});
        terms_.push_back({"desk",localizer.Text("asset.desk","Desk"),C::Furniture});
        terms_.push_back({"bench",localizer.Text("asset.bench","Bench"),C::Furniture});
        terms_.push_back({"bed",localizer.Text("asset.bed","Bed"),C::Furniture});
        terms_.push_back({"cabinet",localizer.Text("asset.cabinet","Cabinet"),C::Furniture});
        terms_.push_back({"wardrobe",localizer.Text("asset.cabinet","Cabinet"),C::Furniture});
        terms_.push_back({"dresser",localizer.Text("asset.cabinet","Cabinet"),C::Furniture});
        terms_.push_back({"counter",localizer.Text("asset.counter","Counter"),C::Furniture});
        terms_.push_back({"shelf",localizer.Text("asset.shelf","Shelf"),C::Furniture});
        terms_.push_back({"shelves",localizer.Text("asset.shelf","Shelf"),C::Furniture});
        terms_.push_back({"bookshelf",localizer.Text("asset.bookshelf","Bookshelf"),C::Furniture});
        terms_.push_back({"stool",localizer.Text("asset.stool","Stool"),C::Furniture});
        terms_.push_back({"lamp",localizer.Text("asset.lamp","Lamp"),C::Furniture});
        terms_.push_back({"lantern",localizer.Text("asset.lantern","Lantern"),C::Props});
        terms_.push_back({"chandelier",localizer.Text("asset.lamp","Lamp"),C::Furniture});
        terms_.push_back({"neon",localizer.Text("asset.light","Light"),C::Props});
        terms_.push_back({"light",localizer.Text("asset.light","Light"),C::Props});
        terms_.push_back({"curtain",localizer.Text("asset.curtain","Curtain"),C::Furniture});
        terms_.push_back({"carpet",localizer.Text("asset.carpet","Carpet"),C::Furniture});
        terms_.push_back({"rug",localizer.Text("asset.carpet","Carpet"),C::Furniture});
        terms_.push_back({"mat",localizer.Text("asset.carpet","Carpet"),C::Furniture});
        terms_.push_back({"pillow",localizer.Text("asset.pillow","Pillow"),C::Furniture});
        terms_.push_back({"cushion",localizer.Text("asset.pillow","Pillow"),C::Furniture});
        terms_.push_back({"television",localizer.Text("asset.tv","Television"),C::Furniture});
        terms_.push_back({"tv",localizer.Text("asset.tv","Television"),C::Furniture});
        terms_.push_back({"computer",localizer.Text("asset.computer","Computer"),C::Props});
        terms_.push_back({"monitor",localizer.Text("asset.computer","Computer"),C::Props});
        terms_.push_back({"laptop",localizer.Text("asset.computer","Computer"),C::Props});
        terms_.push_back({"fridge",localizer.Text("asset.appliance","Appliance"),C::Furniture});
        terms_.push_back({"refrigerator",localizer.Text("asset.appliance","Appliance"),C::Furniture});
        terms_.push_back({"microwave",localizer.Text("asset.appliance","Appliance"),C::Furniture});
        terms_.push_back({"washer",localizer.Text("asset.appliance","Appliance"),C::Furniture});
        terms_.push_back({"furniture",localizer.Text("asset.furniture","Furniture"),C::Furniture});
        terms_.push_back({"road",localizer.Text("asset.road","Road"),C::Roads});
        terms_.push_back({"street",localizer.Text("asset.street","Street"),C::Roads});
        terms_.push_back({"highway",localizer.Text("asset.highway","Highway"),C::Roads});
        terms_.push_back({"bridge",localizer.Text("asset.bridge","Bridge"),C::Roads});
        terms_.push_back({"pier",localizer.Text("asset.pier","Bridge pier"),C::Roads});
        terms_.push_back({"bollard",localizer.Text("asset.bollard","Bollard"),C::Roads});
        terms_.push_back({"hydrant",localizer.Text("asset.hydrant","Fire hydrant"),C::Props});
        terms_.push_back({"billboard",localizer.Text("asset.billboard","Billboard"),C::Props});
        terms_.push_back({"ramp",localizer.Text("asset.ramp","Ramp"),C::Roads});
        terms_.push_back({"sidewalk",localizer.Text("asset.sidewalk","Sidewalk"),C::Roads});
        terms_.push_back({"pavement",localizer.Text("asset.sidewalk","Sidewalk"),C::Roads});
        terms_.push_back({"rail",localizer.Text("asset.rail","Rail"),C::Roads});
        terms_.push_back({"barrier",localizer.Text("asset.barrier","Barrier"),C::Roads});
        terms_.push_back({"guardrail",localizer.Text("asset.guardrail","Guardrail"),C::Roads});
        terms_.push_back({"traffic",localizer.Text("asset.traffic","Traffic"),C::Roads});
        terms_.push_back({"sign",localizer.Text("asset.sign","Sign"),C::Props});
        terms_.push_back({"car",localizer.Text("asset.car","Car"),C::Vehicles});
        terms_.push_back({"vehicle",localizer.Text("asset.vehicle","Vehicle"),C::Vehicles});
        terms_.push_back({"bus",localizer.Text("asset.bus","Bus"),C::Vehicles});
        terms_.push_back({"truck",localizer.Text("asset.truck","Truck"),C::Vehicles});
        terms_.push_back({"taxi",localizer.Text("asset.taxi","Taxi"),C::Vehicles});
        terms_.push_back({"bike",localizer.Text("asset.bike","Bicycle"),C::Vehicles});
        terms_.push_back({"bicycle",localizer.Text("asset.bike","Bicycle"),C::Vehicles});
        terms_.push_back({"motorcycle",localizer.Text("asset.motorcycle","Motorcycle"),C::Vehicles});
        terms_.push_back({"scooter",localizer.Text("asset.scooter","Scooter"),C::Vehicles});
        terms_.push_back({"boat",localizer.Text("asset.boat","Boat"),C::Vehicles});
        terms_.push_back({"wheel",localizer.Text("asset.wheel","Wheel"),C::Vehicles});
        terms_.push_back({"tire",localizer.Text("asset.tire","Tire"),C::Vehicles});
        terms_.push_back({"building",localizer.Text("asset.building","Building"),C::Buildings});
        terms_.push_back({"house",localizer.Text("asset.house","House"),C::Buildings});
        terms_.push_back({"wall",localizer.Text("asset.wall","Wall"),C::Buildings});
        terms_.push_back({"floor",localizer.Text("asset.floor","Floor"),C::Buildings});
        terms_.push_back({"roof",localizer.Text("asset.roof","Roof"),C::Buildings});
        terms_.push_back({"door",localizer.Text("asset.door","Door"),C::Buildings});
        terms_.push_back({"window",localizer.Text("asset.window","Window"),C::Buildings});
        terms_.push_back({"stairs",localizer.Text("asset.stairs","Stairs"),C::Buildings});
        terms_.push_back({"stair",localizer.Text("asset.stairs","Stairs"),C::Buildings});
        terms_.push_back({"step",localizer.Text("asset.step","Step"),C::Buildings});
        terms_.push_back({"fence",localizer.Text("asset.fence","Fence"),C::Buildings});
        terms_.push_back({"pillar",localizer.Text("asset.pillar","Pillar"),C::Buildings});
        terms_.push_back({"column",localizer.Text("asset.pillar","Pillar"),C::Buildings});
        terms_.push_back({"platform",localizer.Text("asset.platform","Platform"),C::Buildings});
        terms_.push_back({"brick",localizer.Text("asset.brick","Brick"),C::Buildings});
        terms_.push_back({"block",localizer.Text("asset.block","Block"),C::Buildings});
        terms_.push_back({"tree",localizer.Text("asset.tree","Tree"),C::Nature});
        terms_.push_back({"bush",localizer.Text("asset.bush","Bush"),C::Nature});
        terms_.push_back({"grass",localizer.Text("asset.grass","Grass"),C::Nature});
        terms_.push_back({"flower",localizer.Text("asset.flower","Flower"),C::Nature});
        terms_.push_back({"plant",localizer.Text("asset.plant","Plant"),C::Nature});
        terms_.push_back({"rock",localizer.Text("asset.rock","Rock"),C::Nature});
        terms_.push_back({"stone",localizer.Text("asset.stone","Stone"),C::Nature});
        terms_.push_back({"foliage",localizer.Text("asset.foliage","Foliage"),C::Nature});
        terms_.push_back({"box",localizer.Text("asset.box","Box"),C::Props});
        terms_.push_back({"crate",localizer.Text("asset.crate","Crate"),C::Props});
        terms_.push_back({"barrel",localizer.Text("asset.barrel","Barrel"),C::Props});
        terms_.push_back({"bin",localizer.Text("asset.bin","Bin"),C::Props});
        terms_.push_back({"trash",localizer.Text("asset.trash","Trash"),C::Props});
        terms_.push_back({"container",localizer.Text("asset.container","Container"),C::Props});
        terms_.push_back({"pipe",localizer.Text("asset.pipe","Pipe"),C::Props});
        terms_.push_back({"screen",localizer.Text("asset.screen","Screen"),C::Props});
        terms_.push_back({"aircon",localizer.Text("asset.aircon","Air conditioner"),C::Props});
        terms_.push_back({"pot",localizer.Text("asset.pot","Pot"),C::Props});
        terms_.push_back({"bottle",localizer.Text("asset.bottle","Bottle"),C::Props});
        terms_.push_back({"book",localizer.Text("asset.book","Book"),C::Props});
        terms_.push_back({"vase",localizer.Text("asset.vase","Vase"),C::Props});
        terms_.push_back({"parasol",localizer.Text("asset.parasol","Parasol"),C::Props});
        terms_.push_back({"umbrella",localizer.Text("asset.umbrella","Umbrella"),C::Props});
        terms_.push_back({"sunshade",localizer.Text("asset.parasol","Parasol"),C::Props});
        terms_.push_back({"coconut",localizer.Text("asset.drink","Drink"),C::Props});
        terms_.push_back({"drink",localizer.Text("asset.drink","Drink"),C::Props});
        terms_.push_back({"beverage",localizer.Text("asset.drink","Drink"),C::Props});
        terms_.push_back({"juice",localizer.Text("asset.drink","Drink"),C::Props});
        terms_.push_back({"coffee",localizer.Text("asset.cup","Cup"),C::Props});
        terms_.push_back({"cup",localizer.Text("asset.cup","Cup"),C::Props});
        terms_.push_back({"mug",localizer.Text("asset.cup","Cup"),C::Props});
        terms_.push_back({"food",localizer.Text("asset.food","Food"),C::Props});
        terms_.push_back({"cake",localizer.Text("asset.food","Food"),C::Props});
        terms_.push_back({"icecream",localizer.Text("asset.food","Food"),C::Props});
        terms_.push_back({"swing",localizer.Text("asset.swing","Swing"),C::Props});
        terms_.push_back({"sculpture",localizer.Text("asset.statue","Statue"),C::Props});
        terms_.push_back({"statue",localizer.Text("asset.statue","Statue"),C::Props});
        terms_.push_back({"balloon",localizer.Text("asset.balloon","Balloon"),C::Props});
        terms_.push_back({"hotairballoon",localizer.Text("asset.balloon","Balloon"),C::Props});
        terms_.push_back({"fountain",localizer.Text("asset.fountain","Fountain"),C::Buildings});
        terms_.push_back({"tent",localizer.Text("asset.canopy","Canopy"),C::Buildings});
        terms_.push_back({"awning",localizer.Text("asset.canopy","Canopy"),C::Buildings});
        terms_.push_back({"canopy",localizer.Text("asset.canopy","Canopy"),C::Buildings});
        terms_.push_back({"gazebo",localizer.Text("asset.canopy","Canopy"),C::Buildings});
        terms_.push_back({"pavilion",localizer.Text("asset.canopy","Canopy"),C::Buildings});
        terms_.push_back({"shop",localizer.Text("asset.shop","Shop"),C::Buildings});
        terms_.push_back({"store",localizer.Text("asset.shop","Shop"),C::Buildings});
        terms_.push_back({"kiosk",localizer.Text("asset.shop","Shop"),C::Buildings});
        terms_.push_back({"vending",localizer.Text("asset.vending","Vending machine"),C::Props});
        terms_.push_back({"signboard",localizer.Text("asset.signboard","Signboard"),C::Props});
        terms_.push_back({"poster",localizer.Text("asset.signboard","Signboard"),C::Props});
        terms_.push_back({"banner",localizer.Text("asset.signboard","Signboard"),C::Props});
        terms_.push_back({"flag",localizer.Text("asset.signboard","Signboard"),C::Props});
        terms_.push_back({"clock",localizer.Text("asset.clock","Clock"),C::Props});
        terms_.push_back({"mirror",localizer.Text("asset.mirror","Mirror"),C::Furniture});
        terms_.push_back({"painting",localizer.Text("asset.painting","Painting"),C::Props});
        terms_.push_back({"arch",localizer.Text("asset.arch","Arch"),C::Buildings});
        terms_.push_back({"gate",localizer.Text("asset.gate","Gate"),C::Buildings});
        terms_.push_back({"ladder",localizer.Text("asset.ladder","Ladder"),C::Buildings});
        terms_.push_back({"palm",localizer.Text("asset.tree","Tree"),C::Nature});
        terms_.push_back({"pine",localizer.Text("asset.tree","Tree"),C::Nature});
        terms_.push_back({"bamboo",localizer.Text("asset.bamboo","Bamboo"),C::Nature});
        terms_.push_back({"cactus",localizer.Text("asset.plant","Plant"),C::Nature});
        terms_.push_back({"beach",localizer.Text("asset.beach","Beach"),C::Props});
        terms_.push_back({"small",localizer.Text("asset.small","Small"),C::All});
        terms_.push_back({"large",localizer.Text("asset.large","Large"),C::All});
        terms_.push_back({"big",localizer.Text("asset.large","Large"),C::All});
        terms_.push_back({"wood",localizer.Text("asset.wood","Wood"),C::All});
        terms_.push_back({"wooden",localizer.Text("asset.wood","Wood"),C::All});
        terms_.push_back({"metal",localizer.Text("asset.metal","Metal"),C::All});
        terms_.push_back({"glass",localizer.Text("asset.glass","Glass"),C::All});
        terms_.push_back({"white",localizer.Text("asset.white","White"),C::All});
        terms_.push_back({"black",localizer.Text("asset.black","Black"),C::All});
        terms_.push_back({"red",localizer.Text("asset.red","Red"),C::All});
        terms_.push_back({"blue",localizer.Text("asset.blue","Blue"),C::All});
        terms_.push_back({"green",localizer.Text("asset.green","Green"),C::All});
        terms_.push_back({"yellow",localizer.Text("asset.yellow","Yellow"),C::All});
        generic_ = localizer.Text("asset.generic", "Scene prop");
        variant_template_ = localizer.Text("asset.variant", "{0} {1}");
        term_index_.reserve(terms_.size() * 2);
        for (std::size_t i = 0; i < terms_.size(); ++i) {
            term_index_.emplace(terms_[i].token, i);
        }
    }
    static std::string_view ShortName(std::string_view path) noexcept {
        const auto dot = path.rfind('.');
        if (dot != std::string_view::npos && dot + 1 < path.size()) return path.substr(dot + 1);
        const auto slash = path.rfind('/');
        return slash == std::string_view::npos ? path : path.substr(slash + 1);
    }
    AssetName Name(std::string_view path) const {
        const auto raw = ShortName(path);
        AssetName result;
        std::array<std::string_view, 8> names{};
        std::size_t name_count{};
        bool classified{};
        std::string variant;
        const auto add_name = [&](std::string_view label) {
            for (std::size_t i = 0; i < name_count; ++i) if (names[i] == label) return;
            if (name_count < names.size()) names[name_count++] = label;
        };
        const auto lookup_term = [&](std::string_view word) -> const Term* {
            if (const auto it = term_index_.find(word); it != term_index_.end()) return &terms_[it->second];
            if (word.size() > 2 && word.back() == 's') {
                if (const auto it = term_index_.find(word.substr(0, word.size() - 1)); it != term_index_.end())
                    return &terms_[it->second];
            }
            return nullptr;
        };
        ForEachWord(raw, [&](std::string_view word) {
            if (!word.empty() && std::isdigit(static_cast<unsigned char>(word[0]))) {
                if (!variant.empty()) variant += '-';
                variant.append(word.data(), word.size());
            }
            if (const auto* term = lookup_term(word)) {
                add_name(term->label);
                if (!classified && term->category != AssetCategory::All) {
                    result.category = term->category;
                    classified = true;
                }
            }
        });
        if (!classified) {
            const auto slash = path.rfind('/');
            const auto dir = slash == std::string_view::npos ? path : path.substr(0, slash);
            ForEachWord(dir, [&](std::string_view word) {
                const auto it = term_index_.find(word);
                if (it != term_index_.end() && terms_[it->second].category != AssetCategory::All) {
                    result.category = terms_[it->second].category;
                    classified = true;
                    if (name_count == 0) add_name(terms_[it->second].label);
                }
            });
        }
        if (name_count == 0) add_name(generic_);
        if (std::any_of(raw.begin(),raw.end(),[](unsigned char c) { return c >= 128; })) {
            result.label = std::string(raw); return result;
        }
        for (std::size_t i = 0; i < name_count && i < 4; ++i) {
            if (!result.label.empty()) result.label += " · ";
            result.label.append(names[i].data(), names[i].size());
        }
        if (variant.empty() && names[0] == generic_) {
            std::uint32_t hash = 2166136261u;
            for (const auto c : path) hash = (hash ^ static_cast<unsigned char>(c))*16777619u;
            variant = std::to_string(hash % 100000);
        }
        if (!variant.empty()) {
            result.label = FormatVariant(result.label, variant);
        }
        return result;
    }
private:
    std::string FormatVariant(std::string_view label, std::string_view variant) const {
        if (variant_template_ == "{0} {1}") {
            std::string out;
            out.reserve(label.size() + 1 + variant.size());
            out.append(label);
            out.push_back(' ');
            out.append(variant);
            return out;
        }
        const std::array args{label, variant};
        return localizer_.Format("asset.variant", "{0} {1}", args);
    }
    template<class Fn>
    static void ForEachWord(std::string_view text, Fn&& fn) {
        char stack_buf[64];
        std::string heap_buf;
        std::size_t len = 0;
        const auto emit = [&] {
            if (len == 0) return;
            if (heap_buf.empty()) fn(std::string_view(stack_buf, len));
            else fn(std::string_view(heap_buf));
            len = 0;
            heap_buf.clear();
        };
        const auto push_ch = [&](char ch) {
            if (heap_buf.empty()) {
                if (len < sizeof(stack_buf)) { stack_buf[len++] = ch; return; }
                heap_buf.assign(stack_buf, len);
            }
            heap_buf.push_back(ch);
            ++len;
        };
        for (std::size_t i = 0; i < text.size(); ++i) {
            const auto c = static_cast<unsigned char>(text[i]);
            if (!std::isalnum(c)) { emit(); continue; }
            if (len > 0) {
                const auto prev = static_cast<unsigned char>(text[i - 1]);
                if ((std::isupper(c) && std::islower(prev)) || (std::isdigit(c) != std::isdigit(prev))) emit();
            }
            push_ch(static_cast<char>(c >= 'A' && c <= 'Z' ? (c + 'a' - 'A') : c));
        }
        emit();
    }
    struct Term { std::string token,label; AssetCategory category; };
    const anomaly::sdk::Localizer& localizer_;
    std::vector<Term> terms_;
    std::unordered_map<std::string_view, std::size_t> term_index_;
    std::string generic_;
    std::string variant_template_;
};
}
