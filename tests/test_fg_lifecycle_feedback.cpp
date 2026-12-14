// Compiles the real production src/feedback.cpp so test_fg_lifecycle exercises
// actual PollReflexLatencyReport, PublishReflexOwnedSleep, ApplyFeedbackResetRequests,
// ResetReflexAiEvidence (including floor-watermark rejection of delayed pre-teardown
// reports), and GetCurrentReflexAiEvidence (Unavailable / FreshZero / Positive).
#include "../src/feedback.cpp"
#include "test_fg_lifecycle.h"

#include <cstring>
#include <mutex>
#include <vector>

namespace fg_lifecycle_test {
namespace {

std::mutex s_ring_mutex;
std::vector<FakeFeedbackReport> s_ring_reports;
std::atomic<uint64_t> s_poll_count{0};
std::atomic<bool> s_reset_inside_get_latency{false};

int __cdecl FakeGetLatency(IUnknown*, NV_LATENCY_RESULT_PARAMS_LOCAL* params) {
    s_poll_count.fetch_add(1, std::memory_order_relaxed);
    if (s_reset_inside_get_latency.exchange(false, std::memory_order_acq_rel)) {
        ResetReflexAiEvidence();
    }
    if (!params) return -1;
    std::memset(params->frameReport, 0, sizeof(params->frameReport));
    std::lock_guard<std::mutex> lock(s_ring_mutex);
    const size_t count = (std::min)(s_ring_reports.size(), size_t{64});
    for (size_t i = 0; i < count; ++i) {
        NV_LATENCY_FRAME_REPORT& dst = params->frameReport[i];
        dst.frameID = s_ring_reports[i].frame_id;
        dst.simStartTime = 100000 + dst.frameID * 10000;
        dst.simEndTime = dst.simStartTime + s_ring_reports[i].sim_duration_us;
        dst.renderSubmitStartTime = dst.simEndTime + 100;
        dst.renderSubmitEndTime = dst.renderSubmitStartTime + 1000;
        dst.presentStartTime = dst.renderSubmitEndTime + 100;
        dst.presentEndTime = dst.presentStartTime + 200;
        dst.driverStartTime = dst.renderSubmitStartTime + 200;
        dst.driverEndTime = dst.presentEndTime + 200;
        dst.gpuRenderStartTime = dst.presentStartTime + 300;
        dst.gpuRenderEndTime = dst.gpuRenderStartTime + s_ring_reports[i].gpu_frame_time_us;
        dst.gpuActiveRenderTimeUs = s_ring_reports[i].gpu_frame_time_us;
        dst.gpuFrameTimeUs = s_ring_reports[i].gpu_frame_time_us;
        dst.aiFrameTimeUs = s_ring_reports[i].ai_frame_time_us;
    }
    return 0;
}

} // namespace

void Feedback_InstallFakeGetLatency() {
    s_get_latency.store(&FakeGetLatency, std::memory_order_release);
}

void Feedback_SetRing(const FakeFeedbackReport* reports, size_t count) {
    std::lock_guard<std::mutex> lock(s_ring_mutex);
    s_ring_reports.assign(reports, reports + count);
}

void Feedback_ClearRing() {
    std::lock_guard<std::mutex> lock(s_ring_mutex);
    s_ring_reports.clear();
}

uint64_t Feedback_PollCount() {
    return s_poll_count.load(std::memory_order_acquire);
}

void Feedback_ResetPollCount() {
    s_poll_count.store(0, std::memory_order_release);
}

uint64_t Feedback_CurrentAiResetGen() {
    return s_reflex_ai_reset_gen.load(std::memory_order_acquire);
}

void Feedback_SimulateDelayedAiSampleStore(
    uint64_t stale_reset_gen,
    uint32_t producer_epoch,
    uint64_t frame_id,
    double ai_us) {
    StoreReflexAiSample(stale_reset_gen, producer_epoch, frame_id, ai_us);
}

void Feedback_SetResetInsideGetLatency(bool enable) {
    s_reset_inside_get_latency.store(enable, std::memory_order_release);
}

size_t Feedback_DrainAdaptationSamples() {
    size_t count = 0;
    ReflexFrameTimeSample sample{};
    while (ConsumeReflexFrameTimeSample(&sample)) {
        ++count;
    }
    return count;
}

} // namespace fg_lifecycle_test
