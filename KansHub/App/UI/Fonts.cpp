#include "Fonts.h"
#include <imgui_internal.h>
#include <cmath>
#include <cstring>
#include "Style.h"
#ifdef _WIN32
#include <dwrite.h>
#include <wrl/client.h>
#endif

namespace Kans::Hub
{
    namespace
    {
#ifdef _WIN32
        using Microsoft::WRL::ComPtr;
        struct Face
        {
            ComPtr<IDWriteFactory>  Factory;
            ComPtr<IDWriteFontFace> Font;
            DWRITE_FONT_METRICS     Metrics {};

            UINT16 Index(UINT32 code) const
            {
                UINT16 index = 0;
                return SUCCEEDED(Font->GetGlyphIndices(&code, 1, &index)) ? index : 0;
            }
        };

        bool LoadFace(ImFontAtlas*, ImFontConfig* source)
        {
            Face                          face;
            ComPtr<IDWriteFontCollection> collection;
            ComPtr<IDWriteFontFamily>     family;
            ComPtr<IDWriteFont>           font;
            UINT32                        index = 0;
            BOOL                          found = FALSE;
            std::wstring                  name(source->Name, source->Name + std::strlen(source->Name));
            if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                                           __uuidof(IDWriteFactory),
                                           reinterpret_cast<IUnknown**>(face.Factory.GetAddressOf()))) ||
                FAILED(face.Factory->GetSystemFontCollection(&collection)) ||
                FAILED(collection->FindFamilyName(name.c_str(), &index, &found)) || !found ||
                FAILED(collection->GetFontFamily(index, &family)) ||
                FAILED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT(source->FontLoaderFlags),
                                                    DWRITE_FONT_STRETCH_NORMAL,
                                                    DWRITE_FONT_STYLE_NORMAL,
                                                    &font)) ||
                FAILED(font->CreateFontFace(&face.Font)))
                return false;
            face.Font->GetMetrics(&face.Metrics);
            source->FontLoaderData = new Face(std::move(face));
            return true;
        }

        bool Rasterize(ImFontAtlas*  atlas,
                       ImFontConfig* source,
                       ImFontBaked*  baked,
                       void*,
                       ImWchar      code,
                       ImFontGlyph* glyph,
                       float*       advance)
        {
            const auto&          face  = *static_cast<Face*>(source->FontLoaderData);
            const auto           index = face.Index(code);
            DWRITE_GLYPH_METRICS metrics {};
            if (!index || FAILED(face.Font->GetDesignGlyphMetrics(&index, 1, &metrics)))
                return false;
            float width = std::round(metrics.advanceWidth * baked->Size / face.Metrics.designUnitsPerEm);
            if (advance)
            {
                *advance = width;
                return true;
            }
            glyph->AdvanceX = width;
            DWRITE_GLYPH_RUN                run {face.Font.Get(), baked->Size, 1, &index, &width};
            ComPtr<IDWriteGlyphRunAnalysis> analysis;
            RECT                            rect {};
            constexpr auto                  texture = DWRITE_TEXTURE_CLEARTYPE_3x1;
            if (FAILED(face.Factory->CreateGlyphRunAnalysis(&run,
                                                            1,
                                                            nullptr,
                                                            DWRITE_RENDERING_MODE_NATURAL,
                                                            DWRITE_MEASURING_MODE_NATURAL,
                                                            0,
                                                            baked->Ascent,
                                                            &analysis)) ||
                FAILED(analysis->GetAlphaTextureBounds(texture, &rect)))
                return false;
            const int w = rect.right - rect.left, h = rect.bottom - rect.top;
            if (!w || !h)
                return true; // Space
            auto& pixels = atlas->Builder->TempBuffer;
            pixels.resize(w * h * 3);
            if (FAILED(analysis->CreateAlphaTexture(texture, &rect, pixels.Data, pixels.Size)))
                return false;

            // Keep vertical hinting. Collapse horizontal subpixels to neutral coverage before
            // blending light type on dark sRGB surfaces. Never bake colour fringes into the atlas.
            const float gamma =
                source->FontLoaderFlags == DWRITE_FONT_WEIGHT_BOLD ? Style::BoldGamma : Style::CoverageGamma;
            for (int i = 0; i < w * h; ++i)
            {
                const auto* rgb      = pixels.Data + 3 * i;
                float       coverage = (rgb[0] + rgb[1] + rgb[2]) / 765.f;
                pixels[i]            = static_cast<unsigned char>(255 * std::pow(coverage, gamma) + .5f);
            }
            glyph->PackId = ImFontAtlasPackAddRect(atlas, w, h);
            if (glyph->PackId == ImFontAtlasRectId_Invalid)
                return false;
            glyph->Visible = true;
            glyph->X0      = float(rect.left);
            glyph->Y0      = float(rect.top);
            glyph->X1      = float(rect.right);
            glyph->Y1      = float(rect.bottom);
            ImFontAtlasBakedSetFontGlyphBitmap(atlas,
                                               baked,
                                               source,
                                               glyph,
                                               ImFontAtlasPackGetRect(atlas, glyph->PackId),
                                               pixels.Data,
                                               ImTextureFormat_Alpha8,
                                               w);
            return true;
        }

        ImFontLoader SystemLoader()
        {
            ImFontLoader loader;
            loader.Name           = "DirectWrite";
            loader.FontSrcInit    = LoadFace;
            loader.FontSrcDestroy = [](ImFontAtlas*, ImFontConfig* source) {
                delete static_cast<Face*>(source->FontLoaderData);
                source->FontLoaderData = nullptr;
            };
            loader.FontSrcContainsGlyph = [](ImFontAtlas*, ImFontConfig* source, ImWchar code) {
                return static_cast<Face*>(source->FontLoaderData)->Index(code) != 0;
            };
            loader.FontBakedInit = [](ImFontAtlas*, ImFontConfig* source, ImFontBaked* baked, void*) {
                if (!source->MergeMode)
                {
                    const auto& metrics = static_cast<Face*>(source->FontLoaderData)->Metrics;
                    baked->Ascent =
                        std::round((baked->Size + metrics.capHeight * baked->Size / metrics.designUnitsPerEm) / 2);
                    baked->Descent = baked->Ascent - baked->Size;
                }
                return true;
            };
            loader.FontBakedLoadGlyph = Rasterize;
            return loader;
        }
#endif
    } // namespace

    void DrawFallback(ImDrawList& draw, ImVec2 pos, Icon icon, float pixels, float scale, ImU32 color)
    {
        auto point = [&](float u, float v) { return ImVec2(pos.x + u * pixels / 20, pos.y + v * pixels / 20); };
        auto line  = [&](float a, float b, float c, float d) {
            draw.AddLine(point(a, b), point(c, d), color, 1.5f * scale);
        };
        switch (icon)
        {
            case Icon::Pin:
            case Icon::PinFilled:
                draw.AddCircleFilled(point(12, 7), pixels / 4, color);
                line(3, 17, 12, 7);
                line(5, 7, 13, 15);
                break;
            case Icon::Grid:
                for (int u : {3, 11})
                    for (int v : {3, 11})
                        draw.AddRectFilled(point(u, v), point(u + 6, v + 6), color);
                break;
            case Icon::List:
                for (int v : {4, 10, 16})
                    line(2, v, 18, v);
                break;
            case Icon::More:
                for (int u : {4, 10, 16})
                    draw.AddCircleFilled(point(u, 10), 1.5f * scale, color);
                break;
            case Icon::Minus:
                line(3, 10, 17, 10);
                break;
            case Icon::Restore:
                draw.AddRect(point(6, 2), point(18, 14), color);
                draw.AddRectFilled(point(2, 6), point(14, 18), Style::Caption);
                draw.AddRect(point(2, 6), point(14, 18), color);
                break;
            case Icon::Maximize:
                draw.AddRect(point(3, 3), point(17, 17), color);
                break;
            case Icon::Close:
                line(4, 4, 16, 16);
                line(4, 16, 16, 4);
                break;
            case Icon::Search:
                draw.AddCircle(point(8, 8), pixels * .28f, color, 0, scale);
                line(12, 12, 18, 18);
                break;
            case Icon::Check:
                line(3, 10, 8, 15);
                line(8, 15, 17, 5);
                break;
            case Icon::Up:
                line(4, 10, 10, 4);
                line(10, 4, 16, 10);
                line(10, 4, 10, 17);
                break;
            case Icon::Down:
            case Icon::Download:
            case Icon::DownloadFilled:
                line(10, 3, 10, 15);
                line(4, 9, 10, 15);
                line(10, 15, 16, 9);
                break;
            case Icon::Expand:
                line(4, 7, 10, 13);
                line(10, 13, 16, 7);
                break;
            case Icon::Next:
            case Icon::Play:
                line(7, 4, 13, 10);
                line(13, 10, 7, 16);
                break;
            case Icon::Pause:
                line(7, 4, 7, 16);
                line(13, 4, 13, 16);
                break;
            case Icon::Info:
                draw.AddCircle(point(10, 10), pixels * .42f, color);
                line(10, 9, 10, 15);
                draw.AddCircleFilled(point(10, 6), scale, color);
                break;
            case Icon::Open:
            case Icon::Folder:
            case Icon::FolderFilled:
                draw.AddRect(point(2, 6), point(18, 17), color);
                draw.AddRectFilled(point(2, 3), point(9, 6), color);
                break;
            case Icon::Sync:
            case Icon::SyncFilled:
            case Icon::Undo:
                draw.PathArcTo(point(10, 10), pixels * .33f, -2.5f, 2.2f);
                draw.PathStroke(color, 0, 1.5f * scale);
                line(5, 2, 5, 8);
                line(5, 8, 11, 8);
                break;
            case Icon::Settings:
            case Icon::SettingsFilled:
                draw.AddCircle(point(10, 10), pixels * .35f, color, 8, 2 * scale);
                draw.AddCircle(point(10, 10), pixels * .14f, color, 0, scale);
                break;
            case Icon::Cube:
            case Icon::CubeFilled:
                line(2, 6, 10, 2);
                line(10, 2, 18, 6);
                line(2, 6, 10, 10);
                line(18, 6, 10, 10);
                line(2, 6, 2, 14);
                line(18, 6, 18, 14);
                line(10, 10, 10, 18);
                line(2, 14, 10, 18);
                line(18, 14, 10, 18);
                break;
            default:
                draw.AddRect(point(3, 3), point(17, 17), color);
                line(3, 9, 17, 9);
                line(9, 9, 9, 17);
                break;
        }
    }

    Fonts LoadFonts(const std::filesystem::path& folder, std::string& message, const char* latin, const char* chinese)
    {
        auto& io      = ImGui::GetIO();
        auto  bundled = [&](const char* name, ImFontConfig config) -> ImFont* {
            auto   path  = folder / name;
            size_t bytes = 0;
            void*  data  = ImFileLoadToMemory(path.generic_u8string().c_str(), "rb", &bytes);
            if (data && bytes && bytes <= size_t(INT_MAX))
            {
                ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "%s", path.filename().u8string().c_str());
                if (auto* font = io.Fonts->AddFontFromMemoryTTF(data, int(bytes), 16, &config))
                    return font;
            }
            else
                ImGui::MemFree(data);
            message = "Could not load " + path.filename().u8string();
            return nullptr;
        };
        auto text = [&](bool bold) {
            auto add = [&](const char* family, bool merge) -> ImFont* {
                ImFontConfig config;
                config.SizePixels = 16;
                config.MergeMode  = merge;
                config.PixelSnapH = true;
#ifdef _WIN32
                static const auto loader = SystemLoader();
                config.FontLoader        = &loader;
                config.FontLoaderFlags   = bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
                ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "%s", family);
                auto* system = io.Fonts->AddFont(&config);
                if (system && !merge)
                    return system;
                // Merged sources are searched per glyph. Neither Windows UI face covers Hangul.
                if (merge && system)
                {
                    ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "Malgun Gothic");
                    io.Fonts->AddFont(&config);
                }
                config.FontLoader      = nullptr;
                config.FontLoaderFlags = 0;
#endif
                // stb measures the whole line instead of the em. Match the Windows cap height.
                config.ExtraSizeScale     = merge ? 1.45f : 1.17f;
                config.RasterizerMultiply = 1.15f;
                if (merge)
                {
                    config.FontNo = 3;
                    return bundled("NotoSansCJK/NotoSansCJK-Regular.ttc", config);
                }
                return bundled(bold ? "Roboto/Roboto-Bold.ttf" : "Roboto/Roboto-Regular.ttf", config);
            };
            auto font = add(latin, false);
            if (!font)
                font = io.Fonts->AddFontDefault();
            add(chinese, true);
            return font;
        };
        io.FontDefault    = text(false);
        auto         bold = text(true);
        ImFontConfig config;
        config.PixelSnapH  = true;
        config.OversampleH = config.OversampleV = 1;
        config.RasterizerMultiply               = Style::IconContrast;
        return {io.FontDefault, bold, bundled("Fluent/Fluent.ttf", config)};
    }
} // namespace Kans::Hub
