#include "../../src/WardrobeIcons.cpp"
#include <iostream>
#include <stdexcept>
#include <chrono>
#include <limits>

static void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
int main(int argc, char** argv) {
    const auto path = std::filesystem::temp_directory_path() / ("owots-icon-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".png");
    try {
        const unsigned char png[] = {137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,8,6,0,0,0,31,21,196,137,0,0,0,13,73,68,65,84,120,156,99,16,84,50,110,0,0,1,149,0,231,107,152,70,56,0,0,0,0,73,69,78,68,174,66,96,130};
        { std::ofstream file{path, std::ios::binary}; file.write(reinterpret_cast<const char*>(png), sizeof(png)); }
        const auto id = owots_ui_icon_load(path.c_str());
        require(id != 0 && icons.at(id).pixels == std::vector<unsigned char>({17,34,51,128}), "RGBA decode changed channels/alpha");
        require(owots_ui_icon_load(L"Z:\\missing-owots-icon.png") == 0, "Missing icon did not fall back");
        { std::ofstream file{path, std::ios::binary}; file << "broken png"; }
        require(owots_ui_icon_load(path.c_str()) == 0, "Corrupt icon accepted");
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(800,600);
        io.DeltaTime = 1.0f / 60;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ImGui::NewFrame();
        ImGui::Begin("test");
        if (argc > 1) {
            const bool corrected = std::string(argv[1]) == "--card-fixed";
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(12,10));
            ImGui::BeginGroup();
            const auto card_origin = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(210,210));
            if (corrected) ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0,10));
            ImGui::Selectable("card", true, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(corrected ? 210 : 0,32));
            if (corrected) ImGui::PopStyleVar();
            const auto name_min = ImGui::GetItemRectMin(), name_max = ImGui::GetItemRectMax();
            ImGui::TextUnformatted("preview");
            ImGui::EndGroup();
            ImGui::PopStyleVar();
            require(std::abs(name_min.x-card_origin.x) < 0.01f && std::abs(name_max.x-(card_origin.x+210)) < 0.01f,
                "Card selection highlight does not align with the image edges");
        }
        require(owots_ui_icon_draw(id,64,64), "Icon failed first atlas registration");
        require(!owots_ui_icon_draw(id, std::numeric_limits<float>::quiet_NaN(), 64), "Nonfinite bounds accepted");
        // Exercise the real drawing path with non-square decoded pixels, not a geometry helper.
        auto check_aspect = [&](int width, int height) {
            Icon sample;
            sample.width = width; sample.height = height;
            sample.pixels.assign(width * height * 4, 255);
            const auto sample_id = next_id++;
            icons.emplace(sample_id, std::move(sample));
            const auto origin = ImGui::GetCursorScreenPos();
            require(owots_ui_icon_draw(sample_id, 80, 80), "Non-square icon draw failed");
            const auto item_size = ImGui::GetItemRectSize();
            require(item_size.x == 80 && item_size.y == 80, "Preview item footprint changed with aspect ratio");
            auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
            const auto first = vertices[vertices.Size - 4].pos;
            const auto opposite = vertices[vertices.Size - 2].pos;
            const float scale = 80.0f / std::max(width, height);
            require(std::abs((opposite.x-first.x) - width*scale) < 0.01f &&
                std::abs((opposite.y-first.y) - height*scale) < 0.01f, "Preview stretched");
            require(std::abs((first.x+opposite.x)*0.5f - (origin.x+40)) < 0.01f &&
                std::abs((first.y+opposite.y)*0.5f - (origin.y+40)) < 0.01f, "Preview not centered");
            owots_ui_icon_release(sample_id);
            wardrobe_icons::collect_released();
        };
        check_aspect(4, 2);
        check_aspect(2, 4);
        ImFontAtlasRect rect;
        require(io.Fonts->GetCustomRect(icons.at(id).rect, &rect), "Icon rectangle missing");
        auto* pixels = static_cast<unsigned char*>(io.Fonts->TexData->GetPixelsAt(rect.x,rect.y));
        require(std::equal(pixels,pixels+4,icons.at(id).pixels.begin()), "Atlas upload changed RGBA");
        const int growth = io.Fonts->AddCustomRect(1024,1024);
        require(growth >= 0 && owots_ui_icon_draw(id,64,64), "Atlas growth invalidated icon draw");
        wardrobe_icons::reset_atlas();
        require(icons.at(id).rect == -1 && owots_ui_icon_draw(id,64,64), "Atlas reset did not permit recreation");
        owots_ui_icon_release(id);
        require(!owots_ui_icon_draw(id,64,64), "Released icon still drawable");
        wardrobe_icons::collect_released();
        require(icons.empty(), "Deferred release leaked icon ownership");
        ImGui::End();
        ImGui::Render();
        ImGui::DestroyContext();
        std::filesystem::remove(path);
        std::cout << "PASS: RGBA, aspect/centering/item bounds, missing/corrupt fallback, atlas growth/reset and deferred release (CPU only)\n";
        return 0;
    } catch (const std::exception& e) {
        std::filesystem::remove(path);
        std::cerr << e.what() << '\n';
        return 1;
    }
}

