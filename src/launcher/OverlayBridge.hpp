#pragma once

#include <jni.h>

namespace events_armor_hud::launcher {

void initializeOverlayBridge(JavaVM* vm);
void setFreelookOverlayVisible(bool visible);
void resetFreelookOverlay();
void pollOverlayBridge();
bool isHudScreenOpen();

}
