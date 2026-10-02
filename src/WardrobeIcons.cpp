#include "WardrobeIcons.hpp"
#include <imgui.h>
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
// Common authoring formats so MOD packages can ship icons without converting to PNG.
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
#define STBI_NO_STDIO
#include "../dependencies/imguizmo/example/stb_image.h"

namespace {
struct Icon {
    std::vector<unsigned char> pixels;
    int width{}, height{}, rect{-1};
    ImFontAtlas* atlas{};
    bool released{};
};
std::mutex gate;
std::unordered_map<uint64_t, Icon> icons;
uint64_t next_id{1};
void remove_rect(Icon& icon) {
    if (icon.atlas && icon.rect >= 0 && ImGui::GetCurrentContext() && icon.atlas == ImGui::GetIO().Fonts)
        icon.atlas->RemoveCustomRect(icon.rect);
    icon.atlas = nullptr;
    icon.rect = -1;
}
}

namespace wardrobe_icons {
void collect_released() {
    std::lock_guard lock{gate};
    for (auto it = icons.begin(); it != icons.end();) {
        if (!it->second.released) { ++it; continue; }
        remove_rect(it->second);
        it = icons.erase(it);
    }
}
void reset_atlas() {
    std::lock_guard lock{gate};
    for (auto& [id, icon] : icons) remove_rect(icon);
}
}

// Private custom-branch ABI. Zero means unavailable; callers render a placeholder.
extern "C" __declspec(dllexport) uint64_t owots_ui_icon_load(const wchar_t* path) noexcept {
    try {
        if (!path) return 0;
        std::ifstream stream{std::filesystem::path{path}, std::ios::binary | std::ios::ate};
        if (!stream) return 0;
        const auto length = stream.tellg();
        if (length <= 0 || length > 4 * 1024 * 1024) return 0;
        std::vector<unsigned char> encoded(static_cast<size_t>(length));
        stream.seekg(0);
        if (!stream.read(reinterpret_cast<char*>(encoded.data()), encoded.size())) return 0;
        int width{}, height{}, channels{};
        if (!stbi_info_from_memory(encoded.data(), static_cast<int>(encoded.size()), &width, &height, &channels) ||
            width < 1 || height < 1 || width > 2048 || height > 2048) return 0;
        std::unique_ptr<unsigned char, decltype(&stbi_image_free)> decoded{
            stbi_load_from_memory(encoded.data(), static_cast<int>(encoded.size()), &width, &height, &channels, 4), stbi_image_free};
        if (!decoded) return 0;
        const float scale = std::min(1.0f, 256.0f / static_cast<float>(std::max(width, height)));
        Icon icon;
        icon.width = std::max(1, static_cast<int>(width * scale));
        icon.height = std::max(1, static_cast<int>(height * scale));
        icon.pixels.resize(icon.width * icon.height * 4);
        for (int y = 0; y < icon.height; ++y)
            for (int x = 0; x < icon.width; ++x) {
                const int sx = x * width / icon.width, sy = y * height / icon.height;
                std::copy_n(decoded.get() + (sy * width + sx) * 4, 4, icon.pixels.data() + (y * icon.width + x) * 4);
            }
        std::lock_guard lock{gate};
        if (icons.size() >= 128) return 0;
        const auto id = next_id++;
        icons.emplace(id, std::move(icon));
        return id;
    } catch (...) { return 0; }
}

extern "C" __declspec(dllexport) void owots_ui_icon_release(uint64_t id) noexcept {
    std::lock_guard lock{gate};
    if (const auto it = icons.find(id); it != icons.end()) it->second.released = true;
}

extern "C" __declspec(dllexport) bool owots_ui_icon_draw(uint64_t id, float width, float height) noexcept {
    try {
        if (!ImGui::GetCurrentContext() || !std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0) return false;
        std::lock_guard lock{gate};
        const auto it = icons.find(id);
        if (it == icons.end() || it->second.released) return false;
        auto& icon = it->second;
        auto* atlas = ImGui::GetIO().Fonts;
        if (!atlas->RendererHasTextures) return false;
        ImFontAtlasRect rect;
        if (icon.atlas != atlas || icon.rect < 0 || !atlas->GetCustomRect(icon.rect, &rect)) {
            icon.rect = atlas->AddCustomRect(icon.width, icon.height, &rect);
            if (icon.rect < 0) return false;
            icon.atlas = atlas;
            if (atlas->TexData->BytesPerPixel != 4) { remove_rect(icon); return false; }
            atlas->TexPixelsUseColors = true;
            for (int row = 0; row < icon.height; ++row)
                std::copy_n(icon.pixels.data() + row * icon.width * 4, icon.width * 4,
                    static_cast<unsigned char*>(atlas->TexData->GetPixelsAt(rect.x, rect.y + row)));
        }
        // Never cache TexRef or UVs: another font/image allocation can grow the atlas.
        if (!atlas->GetCustomRect(icon.rect, &rect)) return false;
        const float scale = std::min(width / icon.width, height / icon.height);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 image_size{icon.width * scale, icon.height * scale};
        const ImVec2 image_min{origin.x + (width - image_size.x) * 0.5f, origin.y + (height - image_size.y) * 0.5f};
        // A stable item rectangle keeps portrait/landscape/missing previews aligned and clickable.
        ImGui::Dummy(ImVec2(width, height));
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), IM_COL32(37, 39, 41, 255), 4.0f);
        draw->AddImage(atlas->TexRef, image_min, ImVec2(image_min.x + image_size.x, image_min.y + image_size.y), rect.uv0, rect.uv1);
        return true;
    } catch (...) { return false; }
}
