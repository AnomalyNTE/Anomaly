#pragma once

#include "character_ipc.hpp"
#include "face_presets.hpp"
#include <cmath>
#include <string_view>

namespace anomaly::plugins::character_ipc {

// Import accepts work asynchronously. Poll motion status for the result
// before changing the selected model or starting playback.
// Calibration is absolute, scoped to the two completed import receipts.
struct GroundRequest {
    std::array<std::uint64_t,2> requests{};
    double partner_height_cm{}, trim_cm{};
    std::uint32_t automatic{}, reserved{};
};
struct GroundResult {
    double lift_cm{};
    std::uint32_t measured{}, reserved{};
};
static_assert(sizeof(GroundRequest)==40 && sizeof(GroundResult)==16);

enum class ImportState : std::uint32_t { none, pending, loaded, failed, cancelled };
struct ImportReceipt {
    std::uint64_t request_id{};
};
struct MotionStatus {
    std::uint32_t external_target{}, loaded{}, playing{};
    ImportState import_state{};
    std::uint64_t import_request{};
    double seconds{}, duration{};
};
enum class PlaybackAction : std::uint32_t { play = 1, pause, stop, seek };
struct PlaybackRequest {
    PlaybackAction action{};
    std::uint32_t reserved{};
    double seconds{}; // Only used by seek.
};
static_assert(sizeof(MotionStatus) == 40 && sizeof(ImportReceipt) == 8 &&
              sizeof(PlaybackRequest) == 16);

// Repeat count includes the first pass. Zero repeats indefinitely.
// Only natural completion sets ended. A seek or explicit stop clears it.
enum class TimelineAction : std::uint32_t { query, configure, restart, play, pause, stop, seek };
struct TimelineRequest {
    std::array<std::uint64_t,2> requests{};
    TimelineAction action{};
    std::uint32_t repeats{};
    double speed{1}, seconds{};
};
struct TimelineResult {
    double seconds{}, duration{};
    std::uint32_t playing{}, ended{};
};
static_assert(sizeof(TimelineRequest)==40 && sizeof(TimelineResult)==24);

// Ordered by limb, then torso. These indices also identify saved joint edits.
inline constexpr std::array<std::string_view,22> kPoseBones{
    "Bip001-L-Clavicle","Bip001-L-UpperArm","Bip001-L-Forearm","Bip001-L-Hand",
    "Bip001-R-Clavicle","Bip001-R-UpperArm","Bip001-R-Forearm","Bip001-R-Hand",
    "Bip001-L-Thigh","Bip001-L-Calf","Bip001-L-Foot","Bip001-L-Toe0",
    "Bip001-R-Thigh","Bip001-R-Calf","Bip001-R-Foot","Bip001-R-Toe0",
    "Bip001-Pelvis","Bip001-Spine","Bip001-Spine1","Bip001-Spine2","Bip001-Neck","Bip001-Head"
};
template<size_t Channels>
struct RoleTuning {
    std::array<float,6> body{}; // forward, right, up (cm), pitch, yaw, roll (degrees)
    std::array<std::array<float,3>,4> targets{}; // anatomical left, up, forward (cm)
    // Local XYZ rotation, XYZ translation, amplitude change in percentage points.
    std::array<std::array<float,7>,kPoseBones.size()> joints{};
    std::array<float,Channels> expressions{};
    bool operator==(const RoleTuning&) const = default;

    bool Valid() const noexcept {
        const auto within=[](float value,float limit) {return std::isfinite(value) && std::abs(value)<=limit;};
        for (size_t axis=0;axis<body.size();++axis)
            if (!within(body[axis],axis<3?150.f:180.f)) return false;
        for (const auto& target:targets)
            for (float value:target) if (!within(value,50.f)) return false;
        for (float value:expressions)
            if (!within(value,100.f)) return false;
        for (const auto& joint:joints) {
            for (size_t axis=0;axis<3;++axis)
                if (!within(joint[axis],180.f) || !within(joint[3+axis],15.f)) return false;
            if (!within(joint[6],100.f)) return false;
        }
        return true;
    }
};
using PoseTuning = RoleTuning<face::Count>;
using PairTuning = std::array<PoseTuning,2>;
template<size_t Channels>
struct TuningMessage {
    std::array<std::uint64_t,2> requests{};
    std::array<RoleTuning<Channels>,2> poses{};
    std::uint32_t query{}, reserved{};
};
using TuningRequest = TuningMessage<face::Count>;
using LegacyTuningRequest = TuningMessage<8>;
struct TuningResult {
    // Per limb: -1 unavailable, 0 original, 1 applied, 2 clamped.
    std::array<std::array<std::int32_t,4>,2> reach{};
};
static_assert(sizeof(LegacyTuningRequest)==1464);
static_assert(sizeof(TuningRequest)==1560 && sizeof(TuningResult)==32);

// A preparation request is followed by one .bpmotion document. Both
// receipts must still match the same live tracks at the handoff.
struct PrepareClip {
    std::uint64_t source{}, role{};
};
struct Handoff {
    GroundRequest ground{};
    TimelineRequest timeline{};
    PairTuning poses{};
};
struct HandoffResult {
    GroundResult ground{};
    TimelineResult timeline{};
};

struct FaceQuery {
    std::array<std::uint64_t,2> requests{};
};
struct FaceStatus {
    // Bits follow PoseTuning::expressions, in the requested role order.
    std::array<std::uint32_t,2> supported{};
    std::array<std::uint32_t,2> failed{};
};
static_assert(sizeof(FaceQuery)==16 && sizeof(FaceStatus)==16);

// Optional per-track override, in receipt order. Zero restores native-first routing.
struct FaceModeRequest {
    std::array<std::uint64_t,2> requests{};
    std::array<std::uint32_t,2> bones_only{};
};
static_assert(sizeof(FaceModeRequest)==24);

static_assert(sizeof(PrepareClip) == 16 && sizeof(Handoff) == 1616 && sizeof(HandoffResult) == 40);

inline constexpr std::uint32_t kMaximumMotionBytes = 4U * 1024U * 1024U;
inline constexpr Endpoint kMotionStatus{
    "anomaly.better-pose.duet-status", 3, 0, sizeof(MotionStatus)};
// Request is a UTF-8 .bpmotion document for the selected external target.
inline constexpr Endpoint kMotionImport{
    "anomaly.better-pose.duet-import", 4, kMaximumMotionBytes, sizeof(ImportReceipt)};
inline constexpr Endpoint kMotionPlayback{
    "anomaly.better-pose.duet-playback", 5, sizeof(PlaybackRequest), 0};
// Poll until external_target is set for this actor.
inline constexpr Endpoint kSelect{
    "anomaly.better-pose.duet-select", 10, sizeof(Actor), sizeof(MotionStatus)};
// Request is the selected Actor handle followed by UTF-8 clip bytes.
inline constexpr Endpoint kBoundImport{
    "anomaly.better-pose.duet-bound-import", 11, kMaximumMotionBytes, sizeof(ImportReceipt)};
inline constexpr Endpoint kGround{
    "anomaly.better-pose.duet-ground", 15, sizeof(GroundRequest), sizeof(GroundResult)};
inline constexpr Endpoint kTimeline{
    "anomaly.better-pose.duet-timeline", 16, sizeof(TimelineRequest), sizeof(TimelineResult)};
inline constexpr Endpoint kLegacyTuning{
    "anomaly.better-pose.duet-tuning", 17, sizeof(LegacyTuningRequest), sizeof(TuningResult)};
inline constexpr Endpoint kFaceStatus{
    "anomaly.better-pose.duet-face-status", 18, sizeof(FaceQuery), sizeof(FaceStatus)};
inline constexpr Endpoint kFaceMode{
    "anomaly.better-pose.duet-face-mode", 24, sizeof(FaceModeRequest), sizeof(FaceStatus)};
inline constexpr Endpoint kTuning{
    "anomaly.better-pose.duet-tuning-v2", 19, sizeof(TuningRequest), sizeof(TuningResult)};
inline constexpr Endpoint kPrepareClip{
    "anomaly.better-pose.duet-prepare", 22, kMaximumMotionBytes, sizeof(ImportReceipt)};
inline constexpr Endpoint kHandoff{
    "anomaly.better-pose.duet-handoff", 23, sizeof(Handoff), sizeof(HandoffResult)};

} // namespace anomaly::plugins::character_ipc
