#pragma once
#include "blueprint.hpp"
#include <anomaly/sdk/cpp.hpp>

namespace creative_mode {
// Layout payloads are separate from settings: config documents are limited to
// 1 MiB and storage entries to 4 MiB. Publish the config reference last so a
// failed save never replaces the last complete layout with partial chunks.
class LayoutStorage {
public:
    static constexpr std::size_t ChunkBytes = Limits::StorageChunkBytes;
    explicit LayoutStorage(const AnomalyStorageServiceV1* storage) : storage_(storage) {}
    SavedLayout Read(const nlohmann::json& record) const {
        const auto size = record.at("bytes").get<std::size_t>();
        const auto parts = record.at("parts").get<std::size_t>();
        const auto generation = record.at("generation").get<std::uint64_t>();
        Require(generation && size >= blueprint_file::HeaderSize && size <= blueprint_file::MaximumBytes+blueprint_file::HeaderSize &&
            parts == (size+ChunkBytes-1)/ChunkBytes);
        std::vector<std::uint8_t> bytes(size);
        for (std::size_t i = 0; i < parts; ++i) {
            const auto length = std::min(ChunkBytes,size-i*ChunkBytes);
            std::size_t actual = length; // storage.read takes capacity in, bytes copied out.
            Require(storage_ && storage_->read && storage_->read(storage_->user,anomaly::sdk::StringView(Path(generation,i)),
                {bytes.data()+i*ChunkBytes,length},&actual).code == 0 && actual == length);
        }
        auto blueprint = blueprint_file::Decode(bytes);
        return {std::move(blueprint.world),std::move(blueprint.items),std::move(blueprint.group_names)};
    }
    nlohmann::json Write(const SavedLayout& layout,const nlohmann::json& previous) const {
        if (layout.items.empty()) return nullptr;
        Require(storage_ && storage_->write_atomic);
        Blueprint blueprint; blueprint.items = layout.items; blueprint.world = layout.world; blueprint.group_names = layout.group_names;
        const auto bytes = blueprint_file::Encode(blueprint);
        const auto generation = previous.is_object() ? previous.at("generation").get<std::uint64_t>()+1 : 1;
        const auto parts = (bytes.size()+ChunkBytes-1)/ChunkBytes;
        for (std::size_t i = 0; i < parts; ++i) {
            const auto length = std::min(ChunkBytes,bytes.size()-i*ChunkBytes);
            Require(storage_->write_atomic(storage_->user,anomaly::sdk::StringView(Path(generation,i)),
                {bytes.data()+i*ChunkBytes,length}).code == 0);
        }
        return {{"generation",generation},{"parts",parts},{"bytes",bytes.size()}};
    }
    void Remove(const nlohmann::json& record) const {
        if (!record.is_object() || !storage_ || storage_->struct_size < offsetof(AnomalyStorageServiceV1, remove) + sizeof(storage_->remove) || !storage_->remove) return;
        const auto generation = record.at("generation").get<std::uint64_t>();
        for (std::size_t i = 0; i < record.at("parts").get<std::size_t>(); ++i)
            static_cast<void>(storage_->remove(storage_->user,anomaly::sdk::StringView(Path(generation,i))));
    }
private:
    static void Require(bool condition) { if (!condition) throw std::runtime_error("Layout storage failed"); }
    static std::string Path(std::uint64_t generation,std::size_t part) {
        return "saved-layout/"+std::to_string(generation)+"-"+std::to_string(part)+".bin";
    }
    const AnomalyStorageServiceV1* storage_{};
};
}
