#include "UkuHudSound.hpp"

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

namespace armor_durability_status::hud {
namespace {

constexpr int kSampleRate = 44100;
constexpr float kTwoPi = 6.28318530717958647692f;
std::atomic<std::int64_t> gLastPlayMs{0};

std::int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::vector<std::int16_t> buildWarningPcm() {
    constexpr float kDuration = 0.26f;
    const int count = static_cast<int>(kSampleRate * kDuration);
    std::vector<std::int16_t> samples(static_cast<std::size_t>(count));
    std::uint32_t noiseState = 0x1234567u;
    auto noise = [&]() {
        noiseState = noiseState * 1664525u + 1013904223u;
        return (static_cast<float>((noiseState >> 9) & 0x7FFFu) / 16384.0f) - 1.0f;
    };
    auto clink = [&](float t, float start, float gain, float baseFreq) {
        const float lt = t - start;
        if (lt < 0.0f || lt > 0.17f) return 0.0f;
        const float decay = std::exp(-lt * 26.0f);
        const float body = std::sin(kTwoPi * baseFreq * lt) * 0.55f
                         + std::sin(kTwoPi * baseFreq * 1.47f * lt) * 0.30f
                         + std::sin(kTwoPi * baseFreq * 2.09f * lt) * 0.18f;
        const float tick = lt < 0.012f ? noise() * (1.0f - lt / 0.012f) * 0.5f : 0.0f;
        return (body * decay + tick) * gain;
    };
    for (int i = 0; i < count; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
        float s = clink(t, 0.0f, 0.75f, 1180.0f) + clink(t, 0.085f, 0.45f, 990.0f);
        s = std::clamp(s, -1.0f, 1.0f) * 0.55f;
        samples[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(s * 32767.0f);
    }
    return samples;
}

void playAsync(std::vector<std::int16_t> pcm) {
    SLObjectItf engineObject = nullptr;
    SLEngineItf engine = nullptr;
    if (slCreateEngine(&engineObject, 0, nullptr, 0, nullptr, nullptr) != SL_RESULT_SUCCESS || !engineObject) return;
    if ((*engineObject)->Realize(engineObject, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) {
        (*engineObject)->Destroy(engineObject);
        return;
    }
    if ((*engineObject)->GetInterface(engineObject, SL_IID_ENGINE, &engine) != SL_RESULT_SUCCESS || !engine) {
        (*engineObject)->Destroy(engineObject);
        return;
    }
    SLObjectItf outputMixObject = nullptr;
    if ((*engine)->CreateOutputMix(engine, &outputMixObject, 0, nullptr, nullptr) != SL_RESULT_SUCCESS || !outputMixObject) {
        (*engineObject)->Destroy(engineObject);
        return;
    }
    if ((*outputMixObject)->Realize(outputMixObject, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) {
        (*outputMixObject)->Destroy(outputMixObject);
        (*engineObject)->Destroy(engineObject);
        return;
    }

    SLDataLocator_AndroidSimpleBufferQueue locBufQueue = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 1};
    SLDataFormat_PCM formatPcm{};
    formatPcm.formatType = SL_DATAFORMAT_PCM;
    formatPcm.numChannels = 1;
    formatPcm.samplesPerSec = SL_SAMPLINGRATE_44_1;
    formatPcm.bitsPerSample = SL_PCMSAMPLEFORMAT_FIXED_16;
    formatPcm.containerSize = SL_PCMSAMPLEFORMAT_FIXED_16;
    formatPcm.channelMask = SL_SPEAKER_FRONT_CENTER;
    formatPcm.endianness = SL_BYTEORDER_LITTLEENDIAN;
    SLDataSource audioSrc = {&locBufQueue, &formatPcm};
    SLDataLocator_OutputMix locOutMix = {SL_DATALOCATOR_OUTPUTMIX, outputMixObject};
    SLDataSink audioSnk = {&locOutMix, nullptr};
    const SLInterfaceID ids[1] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE};
    const SLboolean req[1] = {SL_BOOLEAN_TRUE};

    SLObjectItf playerObject = nullptr;
    if ((*engine)->CreateAudioPlayer(engine, &playerObject, &audioSrc, &audioSnk, 1, ids, req) != SL_RESULT_SUCCESS || !playerObject) {
        (*outputMixObject)->Destroy(outputMixObject);
        (*engineObject)->Destroy(engineObject);
        return;
    }
    if ((*playerObject)->Realize(playerObject, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) {
        (*playerObject)->Destroy(playerObject);
        (*outputMixObject)->Destroy(outputMixObject);
        (*engineObject)->Destroy(engineObject);
        return;
    }

    SLAndroidSimpleBufferQueueItf bufferQueue = nullptr;
    SLPlayItf play = nullptr;
    const bool okQueue = (*playerObject)->GetInterface(playerObject, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &bufferQueue) == SL_RESULT_SUCCESS && bufferQueue;
    const bool okPlay = (*playerObject)->GetInterface(playerObject, SL_IID_PLAY, &play) == SL_RESULT_SUCCESS && play;
    if (okQueue && okPlay) {
        if ((*bufferQueue)->Clear(bufferQueue) == SL_RESULT_SUCCESS &&
            (*bufferQueue)->Enqueue(bufferQueue, pcm.data(), static_cast<SLuint32>(pcm.size() * sizeof(std::int16_t))) == SL_RESULT_SUCCESS &&
            (*play)->SetPlayState(play, SL_PLAYSTATE_PLAYING) == SL_RESULT_SUCCESS) {
            const int totalMs = static_cast<int>((static_cast<double>(pcm.size()) / kSampleRate) * 1000.0) + 120;
            for (int waited = 0; waited < totalMs; waited += 20) {
                SLAndroidSimpleBufferQueueState state{};
                if ((*bufferQueue)->GetState(bufferQueue, &state) == SL_RESULT_SUCCESS && state.count == 0 && waited > 60) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            (*play)->SetPlayState(play, SL_PLAYSTATE_STOPPED);
        }
    }

    (*playerObject)->Destroy(playerObject);
    (*outputMixObject)->Destroy(outputMixObject);
    (*engineObject)->Destroy(engineObject);
}

} // namespace

void playWarningSound() {
    const std::int64_t now = nowMs();
    std::int64_t last = gLastPlayMs.load(std::memory_order_acquire);
    if (now - last < 140) return;
    if (!gLastPlayMs.compare_exchange_strong(last, now, std::memory_order_acq_rel)) return;
    try {
        std::vector<std::int16_t> pcm = buildWarningPcm();
        std::thread([pcm = std::move(pcm)]() mutable { playAsync(std::move(pcm)); }).detach();
    } catch (...) {
    }
}

} // namespace armor_durability_status::hud
