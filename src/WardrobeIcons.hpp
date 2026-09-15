#pragma once

namespace wardrobe_icons {
// Render thread, with the current ImGui context. Release requests may originate elsewhere.
void collect_released();
void reset_atlas();
}
