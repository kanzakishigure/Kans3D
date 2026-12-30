#pragma once
#include <imgui_internal.h>
#include <glm/gtc/packing.hpp>
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Asset/Importer/Sprite/SpriteImport.h"
#include "Kans3D/Asset/Importer/Texture/TextureSource.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Asset/SourceAssetMetaSerializer.h"
#include "Kans3D/Renderer/Resource/Texture.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Assets/SceneAssetImportQueue.h"
#include "SpriteBones.h"
#include "SpriteEditorLayout.h"
#include "UI/Windows/AssetEditorWindow.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    class SpriteDocument final : public AssetEditorDocument
    {
        using Box    = glm::uvec4;
        using Path   = std::filesystem::path;
        using Frames = std::vector<SpriteRegion>;
        EditorAssetImportService&       m_Service;
        SceneAssetImportQueue&          m_Queue;
        Path                            m_File;
        SourceAssetMetadata             m_Source;
        std::filesystem::file_time_type m_Time {};
        TextureData                     m_Image;
        Ref<Texture2D>                  m_Preview[2];
        Ref<Texture2D>                  m_LitPicture;
        std::array<TextureData, 3>      m_Maps;
        bool                            m_Light = false;
        glm::vec2                       m_LightPosition {.5f};
        AssetDocument                   m_History;
        Frames                          m_Frames, m_Start;
        std::set<uint64_t>              m_Selection;
        float                           m_Units = 100;
        std::string                     m_Error;
        bool             m_Alpha = false, m_Pixels = false, m_Cutting = false, m_Keep = true, m_DrawNew = false;
        SpriteSettings   m_Cut;
        std::vector<Box> m_Boxes;
        float            m_Zoom = 0;
        bool             m_Fit = true, m_InlineTools = false;
        ImVec2           m_Pan {}, m_Down {};
        int              m_Handle = 0;
        ImGuiID          m_Edit   = 0;
        SpriteBones                     m_Bones;
        void                            BonePage();
        bool                            FitsPicture(const Frames&);
        static void                     SyncSkeletonID(Frames&, const SourceAssetMetadata&);
        bool                            PublishedRig(const SourceAssetMetadata&);

        std::string Snapshot() const { return nlohmann::json::array({m_Units, WriteSpriteRecords(m_Frames)}).dump(); }
        void        Changed(bool group = false)
        {
            auto id = group ? ImGui::GetActiveID() : 0;
            auto next = Snapshot();
            if (next == m_History.Current)
                return;
            if (id && id == m_Edit)
                m_History.Current = std::move(next);
            else
                m_History.Commit(std::move(next));
            m_Edit = id;
        }
        bool Fail(std::string error)
        {
            m_Error = std::move(error);
            return false;
        }
        template<class T>
        bool Read(std::variant<T, AssetError> value, T& out)
        {
            if (auto* error = std::get_if<AssetError>(&value))
                return Fail(error->Message);
            out = std::get<T>(std::move(value));
            return true;
        }
        bool LoadSnapshot(const std::string& text)
        {
            try
            {
                auto  data  = nlohmann::json::parse(text);
                float units = data.at(0).get<float>();
                if (!(units > 0) || !std::isfinite(units))
                    return Fail("Enter a positive number of pixels per unit.");
                if (!Read(ReadSpriteRecords(data.at(1).get<std::string>()), m_Frames))
                    return false;
                SyncSkeletonID(m_Frames, m_Source);
                m_Units = units;
                m_Selection.clear();
                m_Edit   = 0;
                m_Handle = 0;
                return true;
            }
            catch (const nlohmann::json::exception& error)
            {
                return Fail(error.what());
            }
        }
        uint64_t NextID() const
        {
            uint64_t last = 1;
            for (const auto& entry : m_Source.LocalIDs)
                last = (std::max)(last, entry.second);
            for (const auto& frame : m_Frames)
                last = (std::max)(last, frame.Local);
            return last + 1;
        }
        void Clamp(SpriteRegion& frame)
        {
            auto& b = frame.Rect;
            b.z     = std::clamp(b.z, 1u, m_Image.Width);
            b.w     = std::clamp(b.w, 1u, m_Image.Height);
            b.x     = (std::min)(b.x, m_Image.Width - b.z);
            b.y     = (std::min)(b.y, m_Image.Height - b.w);
            auto& v = frame.Border;
            v       = glm::clamp(v, glm::vec4(0), glm::vec4(b.z, b.w, b.z, b.w));
            v.z     = (std::min)(v.z, b.z - v.x);
            v.w     = (std::min)(v.w, b.w - v.y);
        }
        void UniqueName(SpriteRegion& row)
        {
            auto base = row.Name;
            for (unsigned suffix = 1;
                 std::any_of(m_Frames.begin(), m_Frames.end(), [&](const auto& r) { return r.Name == row.Name; });
                 ++suffix)
                row.Name = base + "_" + std::to_string(suffix);
        }
        bool ReconcileSavedSource(const SourceAssetMetadata& current)
        {
            return current.sourceAssetID == m_Source.sourceAssetID &&
                   current.Import.Importer == m_Source.Import.Importer &&
                   current.Import.Settings == m_Source.Import.Settings &&
                   (current.SpriteRecords == m_Source.SpriteRecords || PublishedRig(current));
        }
        bool Metadata(SourceAssetMetadata& source)
        {
            auto path = m_File;
            path += ".kmeta";
            return Read(SourceAssetMetaSerializer::Load(path, m_Service.LogicalSourcePath(m_File)), source);
        }

    public:
        SpriteDocument(EditorAssetImportService& service, SceneAssetImportQueue& queue, Path file) :
            m_Service(service), m_Queue(queue), m_File(std::move(file))
        {
            Revert();
        }
        std::function<bool(const SpriteFigure&, bool)> PlaceFigure;
        bool                                           RigParts(int spacing);
        bool                                           AutoWeights(uint64_t local);
        SpriteBones&                                   BoneTools() { return m_Bones; }
        const Path&   GetFile() const override { return m_File; }
        void          SetFile(const Path& file) override { m_File = file; }
        SourceAssetID Source() const { return m_Source.sourceAssetID; }
        void          Refresh()
        {
            if (m_Handle)
                return;
            std::error_code error;
            const auto      time = std::filesystem::last_write_time(m_File, error);
            if (error)
            {
                Fail("Cannot read " + m_File.filename().u8string() + ": " + error.message());
                return;
            }
            SourceAssetMetadata current;
            if (!Metadata(current))
                return;
            if (time == m_Time && ReconcileSavedSource(current))
                m_Source = std::move(current);
            else if (!IsDirty())
                Revert();
        }
        bool IsDirty() const override { return m_History.Dirty(); }
        bool CanUndo() const override { return !m_History.Undo.empty(); }
        bool CanRedo() const override { return !m_History.Redo.empty(); }
        void Undo() override
        {
            if (CanUndo())
            {
                m_History.Step(false);
                LoadSnapshot(m_History.Current);
            }
        }
        void Redo() override
        {
            if (CanRedo())
            {
                m_History.Step(true);
                LoadSnapshot(m_History.Current);
            }
        }
        AutosaveSource CaptureAutosave() override
        {
            return {m_File, "Sprites", [text = m_History.Current] { return text; }};
        }
        bool Recover(const std::string& text)
        {
            if (m_Image.Mips.empty() || !LoadSnapshot(text))
                return false;
            Changed();
            return true;
        }
        const Frames&      Regions() const { return m_Frames; }
        const std::string& Error() const { return m_Error; }
        void               Revert() override
        {
            SourceAssetMetadata   source;
            TextureImportSettings settings;
            TextureData           image;
            Frames                frames;
            std::error_code       error;
            auto                  time = std::filesystem::last_write_time(m_File, error);
            if (error)
            {
                Fail(error.message());
                return;
            }
            if (!Metadata(source) || !Read(ParseTextureImportSettings(source.Import.Settings), settings) ||
                !Read(ParseTextureSource(m_File, settings), image) ||
                !Read(ReadSpriteRecords(source.SpriteRecords), frames))
                return;
            if (image.Kind != TextureKind::Texture2D)
            {
                Fail("Choose a 2D picture.");
                return;
            }
            if (IsBlockCompressed(image.Format) && !Read(DecodeTextureBlocks(image, 1), image))
                return;
            m_Image        = std::move(image);
            m_Image.Filter = TextureFilter::Nearest;
            m_Time         = time;
            m_Preview[0].reset();
            m_Preview[1].reset();
            m_LitPicture.reset();
            m_Light    = false;
            m_Maps     = {};
            m_Source   = std::move(source);
            m_Units    = settings.Sprites.PixelsPerUnit;
            m_Cut      = settings.Sprites;
            m_Cut.Mode = SpriteMode::Several;
            if (m_Cut.Cut == SpriteCut::Manual)
                m_Cut.Cut = SpriteCut::Cell;
            m_Frames = std::move(frames);
            m_Selection.clear();
            m_Edit    = 0;
            m_Zoom    = 0;
            m_Handle  = 0;
            m_Cutting = false;
            m_Error.clear();
            m_History.Reset({}, Snapshot());
        }
        bool Save() override
        {
            if (!IsDirty())
                return true;
            SourceAssetMetadata current;
            if (!Metadata(current))
                return false;
            std::error_code error;
            if (std::filesystem::last_write_time(m_File, error) != m_Time || error || !ReconcileSavedSource(current))
                return Fail("The picture or its settings changed. Revert to reload.");
            auto  config = current.Import;
            auto& values = config.Settings;
            for (auto it = values.begin(); it != values.end();)
                if (it->first.rfind("sprite_edit.", 0) == 0)
                    it = values.erase(it);
                else
                    ++it;
            // Whole-picture sprites have a script path without a frame suffix.
            const bool whole =
                values["sprites"] == "one" &&
                std::count_if(m_Frames.begin(), m_Frames.end(), [](const auto& r) { return !r.Removed; }) == 1 &&
                std::any_of(m_Frames.begin(), m_Frames.end(), [&](const auto& r) {
                    return !r.Removed && r.Rect == Box(0, 0, m_Image.Width, m_Image.Height) &&
                           current.LocalIDs.count("sprite:" + std::to_string(r.Local));
                });
            values["sprites"] = whole ? "one" : "several";
            if (!whole)
                values["sprite_cut"] = "manual";
            values["sprite_pixels_per_unit"] = nlohmann::json(m_Units).dump();
            Frames checked;
            if (!Read(ReadSpriteRecords(WriteSpriteRecords(m_Frames)), checked))
                return false;
            for (const auto& row : checked)
            {
                if (row.Removed)
                    continue;
                auto b = row.Rect;
                if (uint64_t(b.x) + b.z > m_Image.Width || uint64_t(b.y) + b.w > m_Image.Height)
                    return Fail("Frame outside picture: " + row.Name);
            }
            const auto records = WriteSpriteRecords(checked);
            auto       saved   = m_Service.SetSourceImportConfiguration(current.sourceAssetID, config, &records);
            if (auto* failure = std::get_if<AssetError>(&saved))
                return Fail(failure->Message);
            if (!Metadata(m_Source))
                return false;
            m_Edit = 0;
            m_Queue.Request({m_File});
            m_History.Saved = m_History.Current;
            m_Error.clear();
            return true;
        }
        void Select(uint64_t id, bool toggle = false)
        {
            m_Edit = 0;
            if (!toggle)
                m_Selection.clear();
            if (id && !m_Selection.insert(id).second)
                m_Selection.erase(id);
        }
        void Add(Box rect)
        {
            SpriteRegion row;
            row.Local = NextID();
            row.Name  = "sprite";
            UniqueName(row);
            row.Rect = rect;
            Clamp(row);
            m_Frames.push_back(row);
            Select(row.Local);
            Changed();
        }
        void Duplicate()
        {
            std::set<uint64_t> copies;
            const size_t       count = m_Frames.size();
            for (size_t i = 0; i < count; ++i)
                if (m_Selection.count(m_Frames[i].Local))
                {
                    auto row  = m_Frames[i];
                    row.Local = NextID();
                    UniqueName(row);
                    ++row.Rect.x;
                    ++row.Rect.y;
                    Clamp(row);
                    copies.insert(row.Local);
                    m_Frames.push_back(row);
                }
            m_Selection = std::move(copies);
            Changed();
        }
        void Delete()
        {
            for (auto& row : m_Frames)
                if (m_Selection.count(row.Local))
                    row.Removed = true;
            m_Selection.clear();
            Changed();
        }
        void Trim()
        {
            for (auto& row : m_Frames)
                if (m_Selection.count(row.Local))
                {
                    auto     b  = row.Rect;
                    uint32_t x0 = m_Image.Width, y0 = m_Image.Height, x1 = 0, y1 = 0;
                    for (uint32_t y = b.y; y < uint64_t(b.y) + b.w && y < m_Image.Height; ++y)
                        for (uint32_t x = b.x; x < uint64_t(b.x) + b.z && x < m_Image.Width; ++x)
                            if (SpritePixelVisible(m_Image, size_t(y) * m_Image.Width + x))
                            {
                                x0 = (std::min)(x, x0);
                                y0 = (std::min)(y, y0);
                                x1 = (std::max)(x + 1, x1);
                                y1 = (std::max)(y + 1, y1);
                            }
                    if (x1)
                    {
                        if (!ResizeSpriteCut(row, {x0, y0, x1 - x0, y1 - y0}))
                        {
                            Fail("Trim misses the mesh on " + row.Name);
                            continue;
                        }
                        Clamp(row);
                    }
                    else
                        Fail("No visible pixels in " + row.Name);
                }
            Changed();
        }
        void PreviewCut(SpriteSettings settings)
        {
            settings.Mode = SpriteMode::Several;
            m_Cut         = settings;
            m_Boxes       = CutSprites(m_Image, settings);
            m_Cutting     = true;
        }
        void ApplyCut(bool keep)
        {
            auto rows = m_Frames;
            auto ids  = m_Source.LocalIDs;
            ids.emplace("texture:root", 1);
            for (auto& row : rows)
            {
                ids.emplace("sprite:" + std::to_string(row.Local), row.Local);
                row.Cut = {};
                if (!keep)
                    row.Removed = true;
            }
            if (auto failure = MatchSpriteFrames(rows, m_Boxes, ids))
            {
                Fail(failure->Message);
                return;
            }
            for (const auto& row : rows)
                if (row.Removed && row.Rig)
                    m_Error += "Missing cut for " + row.Name + ". Weights kept in the removed frame. ";
            m_Frames = std::move(rows);
            for (auto& row : m_Frames)
                if (!row.Removed)
                    Clamp(row);
            m_Selection.clear();
            m_Cutting = false;
            Changed();
        }
        void Edit(uint64_t id, SpriteRegion value, bool group = false)
        {
            for (auto& row : m_Frames)
                if (row.Local == id && !row.Removed)
                {
                    if (value.Name.empty() || std::any_of(m_Frames.begin(), m_Frames.end(), [&](const auto& other) {
                            return other.Local != id && !other.Removed && other.Name == value.Name;
                        }))
                    {
                        Fail("Choose a unique frame name.");
                        return;
                    }
                    m_Error.clear();
                    value.Local   = id;
                    value.Removed = false;
                    Clamp(value);
                    if (row.Rig && row.Rect != value.Rect)
                    {
                        auto cut   = value.Rect;
                        value.Rect = row.Rect;
                        if (!ResizeSpriteCut(value, cut))
                        {
                            Fail("Cut misses the mesh on " + row.Name);
                            return;
                        }
                    }
                    row = std::move(value);
                    Changed(group);
                    return;
                }
        }
        void Move(glm::ivec2 delta, bool commit = true)
        {
            for (const auto& row : m_Frames)
                if (m_Selection.count(row.Local))
                {
                    auto b = row.Rect;
                    if (b.z <= m_Image.Width && b.w <= m_Image.Height)
                    {
                        delta.x = std::clamp(delta.x, -int(b.x), int(m_Image.Width) - int(b.x) - int(b.z));
                        delta.y = std::clamp(delta.y, -int(b.y), int(m_Image.Height) - int(b.y) - int(b.w));
                    }
                }
            for (auto& row : m_Frames)
                if (m_Selection.count(row.Local))
                {
                    row.Rect.x = uint32_t((std::max)(0, int(row.Rect.x) + delta.x));
                    row.Rect.y = uint32_t((std::max)(0, int(row.Rect.y) + delta.y));
                    Clamp(row);
                }
            if (commit)
                Changed();
        }
        void SetUnits(float value, bool group = false)
        {
            if (value > 0 && std::isfinite(value))
            {
                m_Units = value;
                Changed(group);
            }
        }
        void DrawToolbarExtras() override
        {
            if (m_Image.Mips.empty())
                return;
            m_InlineTools = ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 10;
            if (!m_InlineTools)
                ViewControls();
        }
        void ViewControls()
        {
            ImGui::Checkbox("Alpha", &m_Alpha);
            ImGui::SameLine();
            if (ImGui::Button("Fit"))
                m_Zoom = 0;
            ImGui::SameLine();
            ImGui::Text("%.0f%%", 100 * m_Zoom);
        }
        void DrawPanel(const std::string&) override
        {
            if (!m_Error.empty())
                ImGui::TextWrapped("%s", m_Error.c_str());
            if (m_Image.Mips.empty())
                return;
            if (m_InlineTools)
                ViewControls();
            if (m_Bones.Open)
                BonePage();
            else
                DrawSpritePanels([&] { Canvas(); }, [&] { Details(); });
            if (m_Edit != ImGui::GetActiveID())
                m_Edit = 0;
        }

    private:
        void Details()
        {
            if (PropertyGrid::BeginGroup("Picture"))
            {
                float units = m_Units;
                if (PropertyGrid::Row(ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 18 ?
                                          "Pixels/unit" :
                                          "Pixels per unit") &&
                    ImGui::InputFloat("##units", &units, 0, 0, "%.4g"))
                    SetUnits(units, true);
                if (m_Image.Format == TexturePixelFormat::RGBA8 && PropertyGrid::Checkbox("Preview light", m_Light) &&
                    m_Light)
                {
                    m_Alpha = false;
                    for (size_t i = 0; i < 3; ++i)
                    {
                        const auto      file = SpriteMapPath(m_File, i);
                        std::error_code error;
                        if (!std::filesystem::exists(file, error))
                        {
                            if (error)
                                Fail(file.u8string() + " " + error.message());
                            continue;
                        }
                        TextureImportSettings settings;
                        settings.GenerateMips = false;
                        settings.Usage        = i == 0 ? TextureUsage::Normal :
                                                i == 1 ? TextureUsage::Data :
                                                         TextureUsage::Color;
                        TextureData map;
                        if (!Read(ParseTextureSource(file, settings), map))
                            continue;
                        if (map.Width != m_Image.Width || map.Height != m_Image.Height ||
                            map.Format != TexturePixelFormat::RGBA8)
                        {
                            Fail(file.filename().u8string() + " must match the sprite sheet.");
                            continue;
                        }
                        m_Maps[i] = std::move(map);
                    }
                    m_LitPicture.reset();
                }
                PropertyGrid::EndGroup();
            }
            if (ImGui::Button("Bones and weights"))
                m_Bones.Open = true;
            ImGui::Checkbox("New frame", &m_DrawNew);
            if (ImGui::Button("Cut"))
                PreviewCut(m_Cut);
            if (m_Cutting)
            {
                bool changed = false;
                if (PropertyGrid::BeginGroup("Cut picture"))
                {
                    int mode = int(m_Cut.Cut);
                    if (PropertyGrid::Row("Cut by") && ImGui::Combo("##cut", &mode, "Cell size\0Grid\0Gaps\0"))
                    {
                        m_Cut.Cut = SpriteCut(mode);
                        changed   = true;
                    }
                    auto pair = [&](const char* label, uint32_t& x, uint32_t& y, int lower) {
                        int v[] = {int(x), int(y)};
                        ImGui::PushID(label);
                        if (PropertyGrid::Row(label) && ImGui::InputInt2("##v", v))
                        {
                            x       = uint32_t((std::max)(v[0], lower));
                            y       = uint32_t((std::max)(v[1], lower));
                            changed = true;
                        }
                        ImGui::PopID();
                    };
                    if (m_Cut.Cut == SpriteCut::Cell)
                        pair("Cell size", m_Cut.Width, m_Cut.Height, 1);
                    if (m_Cut.Cut == SpriteCut::Count)
                        pair("Columns, rows", m_Cut.Columns, m_Cut.Rows, 1);
                    if (m_Cut.Cut != SpriteCut::Automatic)
                    {
                        pair("Offset", m_Cut.OffsetX, m_Cut.OffsetY, 0);
                        pair("Spacing", m_Cut.SpacingX, m_Cut.SpacingY, 0);
                    }
                    int policy = m_Keep ? 0 : 1;
                    if (PropertyGrid::Row("Existing") && ImGui::Combo("##keep", &policy, "Keep matches\0Replace all\0"))
                        m_Keep = !policy;
                    PropertyGrid::EndGroup();
                }
                if (changed)
                    PreviewCut(m_Cut);
                ImGui::Text("%zu frames", m_Boxes.size());
                if (ImGui::Button("Apply"))
                    ApplyCut(m_Keep);
                ImGui::SameLine();
                if (ImGui::Button("Cancel"))
                    m_Cutting = false;
                return;
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(m_Selection.empty());
            if (ImGui::Button("Trim"))
                Trim();
            if (ImGui::Button("Duplicate"))
                Duplicate();
            ImGui::SameLine();
            if (ImGui::Button("Delete"))
                Delete();
            ImGui::EndDisabled();
            for (auto& row : m_Frames)
                if (m_Selection.size() == 1 && m_Selection.count(row.Local) && PropertyGrid::BeginGroup("Frame"))
                {
                    auto r      = row;
                    bool edited = false;
                    if (PropertyGrid::Row("Name"))
                        edited |= ImGui::InputText("##name", &r.Name);
                    auto b = glm::ivec4(r.Rect);
                    if (PropertyGrid::Row("Left, top"))
                        edited |= ImGui::InputInt2("##pos", &b.x);
                    if (PropertyGrid::Row("Size"))
                        edited |= ImGui::InputInt2("##size", &b.z);
                    r.Rect     = Box(glm::max(b, glm::ivec4(0, 0, 1, 1)));
                    int preset = 9;
                    for (int i = 0; i < 9; ++i)
                        if (r.Pivot == glm::vec2((i % 3) * .5f, 1 - (i / 3) * .5f))
                            preset = i;
                    if (PropertyGrid::Row("Pivot") &&
                        ImGui::Combo("##preset",
                                     &preset,
                                     "Top left\0Top\0Top right\0Left\0Centre\0Right\0Bottom left\0Bottom\0Bottom "
                                     "right\0Custom\0") &&
                        preset < 9)
                    {
                        r.Pivot = {(preset % 3) * .5f, 1 - (preset / 3) * .5f};
                        edited  = true;
                    }
                    if (PropertyGrid::Row("In pixels"))
                        ImGui::Checkbox("##pixels", &m_Pixels);
                    auto scale = m_Pixels ? glm::vec2(row.Rect.z, row.Rect.w) : glm::vec2(1);
                    auto pivot = r.Pivot * scale;
                    if (PropertyGrid::Row("Pivot X, Y") &&
                        ImGui::DragFloat2("##pivot", &pivot.x, m_Pixels ? 1.f : .01f))
                    {
                        r.Pivot = pivot / scale;
                        edited  = true;
                    }
                    if (PropertyGrid::Row("Left, bottom"))
                        edited |= ImGui::DragFloat2("##lb", &r.Border.x, 1, 0, 0, "%.0f");
                    if (PropertyGrid::Row("Right, top"))
                        edited |= ImGui::DragFloat2("##rt", &r.Border.z, 1, 0, 0, "%.0f");
                    if (edited)
                        Edit(row.Local, r, true);
                    PropertyGrid::EndGroup();
                }
            ImGui::Separator();
            for (const auto& row : m_Frames)
                if (!row.Removed)
                {
                    ImGui::PushID(&row);
                    if (ImGui::Selectable(row.Name.c_str(), m_Selection.count(row.Local) != 0))
                        Select(row.Local, ImGui::GetIO().KeyCtrl);
                    if (ImGui::BeginDragDropSource())
                    {
                        auto key = AssetID(Source(), row.Local).ToString();
                        ImGui::SetDragDropPayload("sprite_asset", key.data(), key.size());
                        ImGui::TextUnformatted(row.Name.c_str());
                        ImGui::EndDragDropSource();
                    }
                    ImGui::PopID();
                }
        }
        bool Upload()
        {
            auto& texture = m_Preview[m_Alpha];
            if (texture)
                return true;
            if (!m_Alpha)
                return Read(Texture2D::CreateFromProduct(m_Image), texture);
            TextureData alpha;
            alpha.Width  = m_Image.Width;
            alpha.Height = m_Image.Height;
            alpha.Origin = m_Image.Origin;
            alpha.Filter = TextureFilter::Nearest;
            auto& pixels = alpha.Mips.emplace_back().Pixels;
            pixels.resize(size_t(alpha.Width) * alpha.Height * 4, std::byte {255});
            auto& src = m_Image.Mips.front().Pixels;
            for (size_t i = 0; i < pixels.size() / 4; ++i)
            {
                float a = 1;
                if (m_Image.AlphaMode != TextureAlphaMode::Opaque)
                {
                    if (m_Image.Format == TexturePixelFormat::RGBA8)
                        a = float(src[i * 4 + 3]) / 255;
                    if (m_Image.Format == TexturePixelFormat::RGBA32Float)
                        std::memcpy(&a, src.data() + i * 16 + 12, 4);
                    if (m_Image.Format == TexturePixelFormat::RGBA16Float)
                    {
                        uint16_t h;
                        std::memcpy(&h, src.data() + i * 8 + 6, 2);
                        a = glm::unpackHalf1x16(h);
                    }
                }
                for (size_t k = 0; k < 3; ++k)
                    pixels[i * 4 + k] = std::byte(uint8_t(std::clamp(a, 0.f, 1.f) * 255));
            }
            return Read(Texture2D::CreateFromProduct(alpha), texture);
        }
        void PreviewLight(glm::vec2 position)
        {
            if (m_LitPicture && position == m_LightPosition)
                return;
            m_LightPosition = position;
            TextureData preview;
            // Limit the live preview to the scale of the panel. The source and cuts stay unchanged.
            float scale        = (std::max)(1.f, float((std::max)(m_Image.Width, m_Image.Height)) / 768.f);
            preview.Width      = (std::max)(1u, uint32_t(m_Image.Width / scale));
            preview.Height     = (std::max)(1u, uint32_t(m_Image.Height / scale));
            preview.Filter     = TextureFilter::Nearest;
            preview.ColorSpace = m_Image.ColorSpace;
            auto& pixels       = preview.Mips.emplace_back().Pixels;
            pixels.resize(size_t(preview.Width) * preview.Height * 4);
            for (uint32_t y = 0; y < preview.Height; ++y)
                for (uint32_t x = 0; x < preview.Width; ++x)
                {
                    glm::vec2 p      = (glm::vec2(x, y) + .5f) / glm::vec2(preview.Width, preview.Height);
                    auto      sample = [&](const TextureData& t, int channel, float fallback) {
                        if (t.Mips.empty())
                            return fallback;
                        auto row = uint32_t(p.y * t.Height);
                        if (t.Origin == TextureOrigin::BottomLeft)
                            row = t.Height - 1 - row;
                        auto index = size_t(row) * t.Width + uint32_t(p.x * t.Width);
                        return float(t.Mips[0].Pixels[index * 4 + channel]) / 255.f;
                    };
                    glm::vec3 n(0, 0, 1);
                    for (int i = 0; i < 3; ++i)
                        n[i] = sample(m_Maps[0], i, n[i] * .5f + .5f) * 2 - 1;
                    auto  dir     = glm::vec3((position - p) * glm::vec2(preview.Width, -float(preview.Height)),
                                              .2f * preview.Height);
                    float diffuse = glm::clamp(glm::dot(n, glm::normalize(dir)), 0.f, 1.f);
                    float light   = glm::mix(1.f, .1f + diffuse, sample(m_Maps[1], 0, 1));
                    for (int i = 0; i < 4; ++i)
                    {
                        float colour = sample(m_Image, i, 1);
                        if (i != 3)
                            colour = colour * light + sample(m_Maps[2], i, 0);
                        pixels[(size_t(y) * preview.Width + x) * 4 + i] =
                            std::byte(uint8_t(glm::clamp(colour, 0.f, 1.f) * 255 + .5f));
                    }
                }
            Read(Texture2D::CreateFromProduct(preview), m_LitPicture);
        }

        void Canvas()
        {
            if (!Upload())
                return;
            const auto origin = ImGui::GetCursorScreenPos(), extent = ImGui::GetContentRegionAvail();
            if (extent.x <= 0 || extent.y <= 0)
                return;
            auto& io    = ImGui::GetIO();
            auto  mouse = io.MousePos;
            ImGui::InvisibleButton(
                "##picture", extent, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
            bool hover = ImGui::IsItemHovered();
            if (m_Zoom == 0)
                m_Fit = true;
            if (m_Fit)
            {
                m_Zoom = (std::min)(extent.x / m_Image.Width, extent.y / m_Image.Height) * .94f;
                m_Pan  = {(extent.x - m_Image.Width * m_Zoom) * .5f, (extent.y - m_Image.Height * m_Zoom) * .5f};
            }
            if (hover && io.MouseWheel)
            {
                m_Fit      = false;
                float zoom = std::clamp(m_Zoom * std::pow(1.25f, io.MouseWheel), .00001f, 512.f);
                m_Pan.x -= (mouse.x - origin.x - m_Pan.x) * (zoom / m_Zoom - 1);
                m_Pan.y -= (mouse.y - origin.y - m_Pan.y) * (zoom / m_Zoom - 1);
                m_Zoom = zoom;
            }
            if (ImGui::IsItemActive() && ImGui::IsMouseDown(2))
            {
                m_Fit = false;
                m_Pan.x += io.MouseDelta.x;
                m_Pan.y += io.MouseDelta.y;
            }
            auto point = [&](float x, float y) {
                return ImVec2(origin.x + m_Pan.x + x * m_Zoom, origin.y + m_Pan.y + y * m_Zoom);
            };
            auto at = point(0, 0), end = point(float(m_Image.Width), float(m_Image.Height));
            auto draw = ImGui::GetWindowDrawList();
            ImGui::PushClipRect(origin, {origin.x + extent.x, origin.y + extent.y}, true);
            draw->PushClipRect(at, end, true);
            auto lo = draw->GetClipRectMin(), hi = draw->GetClipRectMax();
            draw->AddRectFilled(at, end, IM_COL32(85, 88, 92, 255));
            for (float y = lo.y; y < hi.y; y += 12)
                for (float x = lo.x; x < hi.x; x += 12)
                    if ((int((y - lo.y) / 12) + int((x - lo.x) / 12)) % 2)
                        draw->AddRectFilled({x, y}, {x + 12, y + 12}, IM_COL32(116, 119, 123, 255));
            if (m_Light && !m_Alpha)
                PreviewLight(hover ? glm::vec2((mouse.x - at.x) / (end.x - at.x), (mouse.y - at.y) / (end.y - at.y)) :
                                     m_LightPosition);
            const auto& displayed = m_Light && !m_Alpha && m_LitPicture ? m_LitPicture : m_Preview[m_Alpha];
            draw->AddImage(ImTextureID(displayed->GetImGuiTextureID()), at, end, {0, 1}, {1, 0});
            if (m_Zoom >= 8)
            {
                for (float x = at.x + std::ceil((lo.x - at.x) / m_Zoom) * m_Zoom; x < hi.x; x += m_Zoom)
                    draw->AddLine({x, lo.y}, {x, hi.y}, IM_COL32(0, 0, 0, 75));
                for (float y = at.y + std::ceil((lo.y - at.y) / m_Zoom) * m_Zoom; y < hi.y; y += m_Zoom)
                    draw->AddLine({lo.x, y}, {hi.x, y}, IM_COL32(0, 0, 0, 75));
            }
            draw->PopClipRect();
            const ImU32 blue = IM_COL32(62, 203, 255, 255), green = IM_COL32(104, 242, 142, 255),
                        gold = IM_COL32(255, 192, 58, 255);
            auto outline     = [&](Box b, ImU32 color) {
                draw->AddRect(point(float(b.x), float(b.y)), point(float(b.x + b.z), float(b.y + b.w)), color);
            };
            uint64_t hit    = 0;
            int      handle = 0;
            if (m_Cutting)
                for (auto b : m_Boxes)
                    outline(b, gold);
            else
                for (auto& r : m_Frames)
                    if (!r.Removed)
                    {
                        auto b        = r.Rect;
                        bool selected = m_Selection.count(r.Local) != 0;
                        outline(b, selected ? gold : blue);
                        ImVec2 a = point(float(b.x), float(b.y)), z = point(float(b.x + b.z), float(b.y + b.w));
                        if (!handle && ImRect(a, z).Contains(mouse))
                            hit = r.Local;
                        if (!selected)
                            continue;
                        auto pivot = point(b.x + r.Pivot.x * b.z, b.y + (1 - r.Pivot.y) * b.w);
                        draw->AddCircleFilled(pivot, 4, gold);
                        auto  v       = r.Border;
                        float lines[] = {
                            a.x + v.x * m_Zoom, z.y - v.y * m_Zoom, z.x - v.z * m_Zoom, a.y + v.w * m_Zoom};
                        if (m_Selection.size() == 1)
                        {
                            for (int i = 0; i < 4; ++i)
                            {
                                float p          = lines[i];
                                bool  horizontal = i % 2;
                                draw->AddLine(horizontal ? ImVec2(a.x, p) : ImVec2(p, a.y),
                                              horizontal ? ImVec2(z.x, p) : ImVec2(p, z.y),
                                              green);
                                if ((horizontal ? mouse.x >= a.x && mouse.x <= z.x :
                                                  mouse.y >= a.y && mouse.y <= z.y) &&
                                    std::abs((horizontal ? mouse.y : mouse.x) - p) < 4)
                                {
                                    hit    = r.Local;
                                    handle = 20 + i;
                                }
                            }
                            for (int i = 0; i < 9; ++i)
                                if (i != 4)
                                {
                                    ImVec2 p {a.x + (z.x - a.x) * (i % 3) * .5f, a.y + (z.y - a.y) * (i / 3) * .5f};
                                    draw->AddRectFilled({p.x - 3, p.y - 3}, {p.x + 3, p.y + 3}, gold);
                                    if (std::abs(mouse.x - p.x) < 5 && std::abs(mouse.y - p.y) < 5)
                                    {
                                        hit    = r.Local;
                                        handle = 1 + i;
                                    }
                                }
                            if (std::abs(mouse.x - pivot.x) < 5 && std::abs(mouse.y - pivot.y) < 5)
                            {
                                hit    = r.Local;
                                handle = 10;
                            }
                        }
                    }
            ImVec2 pos {(mouse.x - at.x) / m_Zoom, (mouse.y - at.y) / m_Zoom};
            if (!m_Cutting && hover && ImGui::IsMouseClicked(0))
            {
                if (m_DrawNew)
                    hit = 0;
                if (hit && io.KeyCtrl)
                    Select(hit, true);
                else if (hit || ImRect(at, end).Contains(mouse))
                {
                    if (!hit || !m_Selection.count(hit))
                        Select(hit);
                    m_Start  = m_Frames;
                    m_Down   = pos;
                    m_Handle = hit ? (handle ? handle : 11) : 12;
                }
            }
            if (m_Handle)
            {
                if (ImGui::IsKeyPressed(ImGuiKey_Escape) || !ImGui::IsMousePosValid())
                {
                    m_Frames = std::move(m_Start);
                    m_Handle = 0;
                    ImGui::PopClipRect();
                    return;
                }
                int  dx = int(std::round(pos.x - m_Down.x)), dy = int(std::round(pos.y - m_Down.y));
                bool finish = !ImGui::IsMouseDown(0);
                if (m_Handle == 12)
                {
                    auto x = std::clamp(int(std::floor(pos.x)), 0, int(m_Image.Width) - 1);
                    auto y = std::clamp(int(std::floor(pos.y)), 0, int(m_Image.Height) - 1);
                    Box  box {uint32_t((std::min)(int(m_Down.x), x)),
                             uint32_t((std::min)(int(m_Down.y), y)),
                             uint32_t(std::abs(int(m_Down.x) - x) + 1),
                             uint32_t(std::abs(int(m_Down.y) - y) + 1)};
                    outline(box, gold);
                    if (finish && (dx || dy || m_DrawNew))
                    {
                        Add(box);
                        m_DrawNew = false;
                    }
                }
                else if (m_Handle == 11)
                {
                    m_Frames = m_Start;
                    Move({dx, dy}, finish);
                }
                else
                {
                    m_Frames = m_Start;
                    for (auto& row : m_Frames)
                        if (m_Selection.count(row.Local))
                        {
                            auto b = glm::ivec4(row.Rect);
                            if (m_Handle == 10)
                                row.Pivot = {(pos.x - b.x) / b.z, 1 - (pos.y - b.y) / b.w};
                            else if (m_Handle >= 20)
                            {
                                float delta[] = {float(dx), float(-dy), float(-dx), float(dy)};
                                row.Border[m_Handle - 20] += delta[m_Handle - 20];
                            }
                            else
                            {
                                int x = (m_Handle - 1) % 3, y = (m_Handle - 1) / 3;
                                if (x == 0)
                                {
                                    dx = std::clamp(dx, -b.x, b.z - 1);
                                    b.x += dx;
                                    b.z -= dx;
                                }
                                if (x == 2)
                                    b.z = std::clamp(b.z + dx, 1, int(m_Image.Width) - b.x);
                                if (y == 0)
                                {
                                    dy = std::clamp(dy, -b.y, b.w - 1);
                                    b.y += dy;
                                    b.w -= dy;
                                }
                                if (y == 2)
                                    b.w = std::clamp(b.w + dy, 1, int(m_Image.Height) - b.y);
                            }
                            if (finish && m_Handle < 10)
                            {
                                if (!ResizeSpriteCut(row, Box(b)))
                                {
                                    Fail("Cut misses the mesh on " + row.Name);
                                    continue;
                                }
                            }
                            else
                                row.Rect = Box(b);
                            Clamp(row);
                        }
                    if (finish)
                        Changed();
                }
                if (finish)
                {
                    m_Handle = 0;
                    m_Start.clear();
                }
            }
            ImGui::PopClipRect();
        }
    };
} // namespace Kans
