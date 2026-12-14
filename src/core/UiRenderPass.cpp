#include "UiRenderPass.hpp"
#include "core/memory/Hooks.hpp"
#include <armor_durability_status/memory/Signatures.hpp>
#include <armor_durability_status/sdk/Offsets.hpp>
#include <array>
#include <atomic>
#include <mutex>
#include <cstdint>
#include <string>

namespace armor_durability_status::core::uirender {
namespace {

using DrawTextFn = void (*)(void*, void*, const void*, std::string&&, const void*, float, std::uint8_t, const void*, const void*);
using FinishFn = void (*)(void*);
DrawTextFn drawTextOriginal = nullptr;
FinishFn finishOriginal = nullptr;
armor_durability_status::hooks::Handle textHook = nullptr;
armor_durability_status::hooks::Handle finishHook = nullptr;
std::array<Callback, 8> callbacks{};
std::atomic_size_t callbackCount{0};
std::mutex registrationMutex;
thread_local void* fontContext = nullptr;
thread_local void* currentFont = nullptr;
thread_local bool drawing = false;

void drawText(void* context, void* font, const void* rect, std::string&& text,
              const void* color, float alpha, std::uint8_t alignment,
              const void* measure, const void* caret) {
    if (!drawing) {
        fontContext = context;
        currentFont = font;
    }
    if (drawTextOriginal) drawTextOriginal(context, font, rect, std::move(text), color, alpha, alignment, measure, caret);
}

void finish(void* context) {
    if (!drawing && context) {
        drawing = true;
        void* font = fontContext == context ? currentFont : nullptr;
        const auto count = callbackCount.load(std::memory_order_acquire);
        for (std::size_t index = 0; index < count; ++index) callbacks[index](context, font);
        drawing = false;
    }
    if (fontContext == context) {
        fontContext = nullptr;
        currentFont = nullptr;
    }
    if (finishOriginal) finishOriginal(context);
}

bool install() {
    if (finishHook) return true;
    const auto target = armor_durability_status::memory::resolve(
        armor_durability_status::memory::SignatureId::MinecraftUIRenderContextFinish);
    if (!target) return false;
    finishHook = armor_durability_status::hooks::install(reinterpret_cast<void*>(target),
        reinterpret_cast<void*>(finish), reinterpret_cast<void**>(&finishOriginal));
    if (!finishHook) return false;
    const auto text = armor_durability_status::memory::resolve(
        armor_durability_status::memory::SignatureId::MinecraftUIRenderContextDrawText);
    if (text) textHook = armor_durability_status::hooks::install(reinterpret_cast<void*>(text),
        reinterpret_cast<void*>(drawText), reinterpret_cast<void**>(&drawTextOriginal));
    return true;
}

}

bool subscribe(Callback callback) {
    if (!callback) return false;
    std::lock_guard lock(registrationMutex);
    const auto count = callbackCount.load(std::memory_order_relaxed);
    for (std::size_t index = 0; index < count; ++index) if (callbacks[index] == callback) return true;
    if (count == callbacks.size() || !install()) return false;
    callbacks[count] = callback;
    callbackCount.store(count + 1, std::memory_order_release);
    return true;
}

}
