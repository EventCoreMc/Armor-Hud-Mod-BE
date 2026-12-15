#pragma once

#include <jni.h>

namespace armor_durability_status::launcher {

void initializeOverlayBridge(JavaVM* vm);
void setFreelookOverlayVisible(bool visible);
void resetFreelookOverlay();
void pollOverlayBridge();
bool isHudScreenOpen();

}
