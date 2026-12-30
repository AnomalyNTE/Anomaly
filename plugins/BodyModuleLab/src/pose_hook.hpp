#pragma once

#include <anomaly/sdk/services/core.h>
#include <anomaly/sdk/services/interop.h>

#include <cstdint>

namespace anomaly_uuepbs::hook_bridge {

void bind_services(const AnomalyCoreServiceV1* core, const AnomalyHookServiceV1* hook) noexcept;
void unbind_services() noexcept;

std::uint64_t total_calls() noexcept;
std::uint64_t total_writes() noexcept;
void note_write() noexcept;

std::uint32_t preferred_buffers_offset() noexcept;
void set_preferred_buffers_offset(std::uint32_t offset) noexcept;

void set_force_update_field(std::uint32_t offset, std::uint8_t bit) noexcept;
std::uint32_t editable_index_offset() noexcept;
void mark_mesh_dirty(std::uintptr_t component) noexcept;

}  // namespace anomaly_uuepbs::hook_bridge
