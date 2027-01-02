#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <filesystem>
#include <utility>

namespace Kans
{
    template<class OnFailure>
    std::pair<ImFont*, ImFont*> LoadEditorFontSet(const std::filesystem::path& folder, OnFailure failure)
    {
        auto LoadFont = [&](const std::filesystem::path& path,
                            float                        size,
                            ImFontConfig                 config = {},
                            const ImWchar*               ranges = nullptr) -> ImFont* {
            // Keep the 1.88 rasterization settings instead of 1.92 automatic oversampling.
            config.OversampleH = 3;
            config.OversampleV = 1;
            // AddFontFromFileTTF asserts when reading fails. Read first so missing/unreadable resources can fall back.
            size_t bytes = 0;
            void*  data  = ImFileLoadToMemory(path.generic_u8string().c_str(), "rb", &bytes);
            if (!data || bytes == 0 || bytes > size_t(INT_MAX))
            {
                if (data)
                    ImGui::MemFree(data);
                failure(path);
                return nullptr;
            }
            ImFormatString(
                config.Name, IM_ARRAYSIZE(config.Name), "%s, %.0fpx", path.filename().u8string().c_str(), size);
            return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(data, int(bytes), size, &config, ranges);
        };

        auto& io = ImGui::GetIO();
        // Dynamic fonts ignore GlyphRanges; exclude everything outside the legacy icon range.
        // Text keeps Latin-1 plus the ellipsis, which cut labels end with.
        static const ImWchar iconRanges[]     = {0xe000, 0xf8ff, 0};
        static const ImWchar textExclusions[] = {1, 0x1f, 0x100, 0x2025, 0x2027, IM_UNICODE_CODEPOINT_MAX, 0};
        static const ImWchar iconExclusions[] = {1, 0xdfff, 0xf900, IM_UNICODE_CODEPOINT_MAX, 0};
        // CJK and other scripts come from the engine's Noto Sans CJK, after Latin-1 and the icons.
        static const ImWchar cjkExclusions[] = {1, 0xff, 0xe000, 0xf8ff, 0};
        const auto           mergeIcons      = [&] {
            ImFontConfig config;
            config.MergeMode          = true;
            config.PixelSnapH         = true;
            config.GlyphMinAdvanceX   = 16.0f;
            config.GlyphExcludeRanges = iconExclusions;
            LoadFont(folder / "FontAwesome/fa-solid-900.ttf", 14.0f, config, iconRanges);
        };
        const auto textFont = [&](const char* name) {
            ImFontConfig textConfig;
            textConfig.GlyphExcludeRanges = textExclusions;
            auto* font                    = LoadFont(folder / name, 16.0f, textConfig);
            if (!font)
            {
                ImFontConfig config;
                config.SizePixels = 16.0f;
                font              = io.Fonts->AddFontDefaultBitmap(&config);
            }
            mergeIcons();
            ImFontConfig cjk;
            cjk.MergeMode          = true;
            cjk.FontNo             = 3; // Faces: JP, KR, SC, TC, HK. TC is the engine's default region.
            cjk.GlyphExcludeRanges = cjkExclusions;
            // Pixel size spans ascent to descent, which is taller in Noto CJK than in Roboto: match the em.
            cjk.ExtraSizeScale = 1.2f;
            LoadFont(folder / "NotoSansCJK/NotoSansCJK-Regular.ttc", 16.0f, cjk);
            return font;
        };
        io.FontDefault = textFont("Roboto/Roboto-Regular.ttf");
        return {io.FontDefault, textFont("Roboto/Roboto-Bold.ttf")};
    }
} // namespace Kans
