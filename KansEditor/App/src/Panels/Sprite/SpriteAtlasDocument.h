#pragma once
#include "SpriteEditorLayout.h"
#include "KansEditorCore/Assets/SceneAssetImportQueue.h"
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Asset/Importer/Sprite/SpriteAtlas.h"
#include <charconv>
#include <chrono>
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/SourceAssetMetaSerializer.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Renderer/Resource/Texture.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "UI/Windows/AssetEditorWindow.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    struct SpriteAtlasIdentity
    {
        using Clock = std::chrono::steady_clock;
        SourceAssetID     ID;
        Clock::time_point RetryAt {};

        template<class Load>
        bool Refresh(Load load, std::string& status, Clock::time_point now = Clock::now())
        {
            if (ID.IsValid())
                return true;
            if (now < RetryAt)
                return false;
            auto source = load();
            if (auto* error = std::get_if<AssetError>(&source))
            {
                status  = error->Message;
                RetryAt = now + std::chrono::seconds(1);
                return false;
            }
            ID = std::get<SourceAssetMetadata>(source).sourceAssetID;
            status.clear();
            return true;
        }
    };

    class SpriteAtlasDocument final : public AssetEditorDocument
    {
        using Path = std::filesystem::path;
        EditorAssetImportService&   m_Service;
        SceneAssetImportQueue&      m_Queue;
        Path                        m_File;
        SpriteAtlasIdentity         m_Identity;
        AssetDocument               m_History;
        std::string                 m_Status, m_Source, m_Generation;
        std::vector<std::string>    m_Warnings;
        std::vector<ProductRecord>  m_Pages;
        std::map<AssetID, uint64_t> m_Area;
        int                         m_Page = 0;
        Ref<Texture2D>              m_Image;
        Ref<const AssetRegistry>    m_Registry;
        uint64_t                    m_Session = 0;

        bool Pack()
        {
            m_Queue.Request({m_File});
            m_Status = "Packing...";
            return true;
        }
        void Refresh()
        {
            auto  snapshot = m_Service.GetSnapshot();
            auto* job      = std::get_if<EditorAssetImportSnapshot>(&snapshot);
            if (!job || job->State == EditorAssetImportState::Building)
                return;
            auto load = [&] {
                return SourceAssetMetaSerializer::Load(Path(m_File) += ".kmeta", m_Service.LogicalSourcePath(m_File));
            };
            if (!m_Identity.Refresh(load, m_Status))
                return;
            if (job->Session != m_Session)
            {
                m_Session = job->Session;
                if (job->Source == m_Identity.ID && job->Error)
                    m_Status = job->Error->Message;
                if (job->Result)
                {
                    auto inspect = [&](const AssetBuildResult& result) {
                        if (result.Source == m_Identity.ID)
                        {
                            m_Warnings = result.Warnings;
                            m_Status.clear();
                        }
                    };
                    inspect(job->Result->Root);
                    for (auto& result : job->Result->Dependents)
                        inspect(result);
                    for (auto& result : job->Result->CheckedSources)
                        inspect(result);
                }
            }
            auto registry = m_Service.GetRuntimeAssetRegistry();
            if (registry == m_Registry)
                return;
            m_Registry = registry;
            auto build = m_Service.PublishedBuild(m_Identity.ID);
            if (build && build->Generation == m_Generation)
                return;
            m_Generation = build ? build->Generation : std::string {};
            m_Pages.clear();
            m_Area.clear();
            m_Image.reset();
            m_Page = 0;
            if (!build)
                return;
            ReadPages(*build, m_Pages, m_Area, m_Status);
        }

    public:
        static void ReadPages(const ProductBuildRecord&    build,
                              std::vector<ProductRecord>&  pages,
                              std::map<AssetID, uint64_t>& filled,
                              std::string&                 status)
        {
            // Each page filename carries the filled area so opening the editor does
            // not require a synchronous file read for every frame in the atlas.
            for (const auto& product : build.Products)
                if (product.Metadata.Type == AssetType::Texture)
                {
                    const auto name      = product.Location.RelativeFile.GetPath().stem().u8string();
                    auto       separator = name.find('-');
                    // Companion textures use just the local ID and share the colour page layout.
                    if (separator == std::string::npos && name == std::to_string(product.Metadata.assetID.GetLocalID()))
                        continue;
                    pages.push_back(product);
                    uint64_t   area      = 0;
                    const auto end       = name.data() + name.size();
                    if (separator == std::string::npos ||
                        std::from_chars(name.data() + separator + 1, end, area).ptr != end || !area)
                        status = "Cannot read the filled area for " + name;
                    filled[product.Metadata.assetID] = area;
                }
        }

    private:
        void ShowPage()
        {
            Refresh();
            if (m_Pages.empty())
            {
                ImGui::TextUnformatted("No pages yet.");
                return;
            }
            const int selected = PageSelector(m_Page, int(m_Pages.size()));
            if (selected != m_Page)
            {
                m_Page = selected;
                m_Image.reset();
            }
            auto& product = m_Pages[m_Page];
            if (!m_Image)
            {
                auto data = ReadRegisteredProduct(m_Service.GetProductDirectory(), product);
                if (auto* e = std::get_if<AssetError>(&data))
                {
                    m_Status = e->Message;
                    return;
                }
                auto& bytes   = std::get<std::vector<std::byte>>(data);
                auto  texture = DecodeTextureProduct(bytes.data(), bytes.size());
                if (auto* e = std::get_if<AssetError>(&texture))
                {
                    m_Status = e->Message;
                    return;
                }
                auto loaded = Texture2D::CreateFromProduct(std::get<TextureData>(texture));
                if (auto* e = std::get_if<AssetError>(&loaded))
                {
                    m_Status = e->Message;
                    return;
                }
                m_Image = std::get<Ref<Texture2D>>(loaded);
            }
            auto width = m_Image->GetWidth(), height = m_Image->GetHeight();
            ImGui::Text(
                "%u x %u   %.1f%% filled", width, height, 100. * m_Area[product.Metadata.assetID] / width / height);
            auto  space = ImGui::GetContentRegionAvail();
            float scale = (std::min)(space.x / width, space.y / height);
            if (scale > 0)
                ImGui::Image(
                    ImTextureID(m_Image->GetImGuiTextureID()), {width * scale, height * scale}, {0, 1}, {1, 0});
        }

    public:
        static int PageSelector(int current, int count)
        {
            int page = current + 1;
            ImGui::SliderInt("Page", &page, 1, count, "%d", ImGuiSliderFlags_AlwaysClamp);
            return std::clamp(page, 1, count) - 1;
        }
        SpriteAtlasDocument(EditorAssetImportService& service, SceneAssetImportQueue& queue, Path file) :
            m_Service(service), m_Queue(queue), m_File(std::move(file))
        {
            Revert();
        }
        const Path& GetFile() const override { return m_File; }
        void        SetFile(const Path& path) override { m_File = path; }
        bool        IsDirty() const override { return m_History.Dirty(); }
        bool        CanUndo() const override { return !m_History.Undo.empty(); }
        bool        CanRedo() const override { return !m_History.Redo.empty(); }
        void        Undo() override
        {
            if (CanUndo())
                m_History.Step(false);
        }
        void Redo() override
        {
            if (CanRedo())
                m_History.Step(true);
        }
        AutosaveSource CaptureAutosave() override
        {
            return {m_File, "Sprite atlas", [text = m_History.Current] { return text; }};
        }
        void Recover(const std::string& text) { m_History.Commit(text); }
        void Revert() override
        {
            m_Identity = {};
            m_Registry.reset();
            auto settings = ReadSpriteAtlas(m_File);
            if (auto* e = std::get_if<AssetError>(&settings))
            {
                m_Status = e->Message;
                return;
            }
            auto data = ReadProductFile(m_File);
            if (auto* e = std::get_if<AssetError>(&data))
            {
                m_Status = e->Message;
                return;
            }
            auto& bytes = std::get<std::vector<std::byte>>(data);
            m_History.Reset(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()),
                            WriteSpriteAtlas(std::get<SpriteAtlasSettings>(settings)));
            m_Status.clear();
        }
        bool Save() override
        {
            if (m_Service.IsReadOnly(m_File))
            {
                m_Status = "Plugin atlases are read-only.";
                return false;
            }
            if (IsDirty())
                if (auto e = m_History.Save(m_File, m_History.Current))
                {
                    m_Status = e->Message;
                    return false;
                }
            return Pack();
        }
        void DrawPanel(const std::string&) override
        {
            if (!m_Status.empty())
                ImGui::TextWrapped("%s", m_Status.c_str());
            if (m_History.Current.empty())
                return;
            DrawSpritePanels([&] { ShowPage(); },
                             [&] {
                                 ImGui::BeginDisabled(m_Service.IsReadOnly(m_File));
                                 Details();
                                 ImGui::EndDisabled();
                             });
        }

    private:
        void Details()
        {
            auto parsed = ParseSpriteAtlas(m_History.Current);
            if (auto* e = std::get_if<AssetError>(&parsed))
            {
                m_Status = e->Message;
                return;
            }
            auto s       = std::get<SpriteAtlasSettings>(parsed);
            bool changed = false;
            if (PropertyGrid::BeginGroup("Atlas"))
            {
                if (PropertyGrid::Row("Largest size") && ImGui::BeginCombo("##limit", std::to_string(s.Size).c_str()))
                {
                    for (unsigned n = 32; n <= 16384; n *= 2)
                        if (ImGui::Selectable(std::to_string(n).c_str(), s.Size == n))
                        {
                            s.Size    = n;
                            s.Padding = (std::min)(s.Padding, n / 2 - 1);
                            changed   = true;
                        }
                    ImGui::EndCombo();
                }
                int padding = int(s.Padding);
                if (PropertyGrid::Row("Padding") && ImGui::InputInt("##padding", &padding))
                {
                    s.Padding = std::clamp(padding, 1, int(s.Size / 2) - 1);
                    changed   = true;
                }
                if (PropertyGrid::Row("BC7 compression"))
                    changed |= ImGui::Checkbox("##bc7", &s.Compress);
                int filter = int(s.Filter);
                if (PropertyGrid::Row("Filter") && ImGui::Combo("##filter", &filter, "Linear\0Nearest\0"))
                {
                    s.Filter = TextureFilter(filter);
                    changed  = true;
                }
                PropertyGrid::EndGroup();
            }
            ImGui::TextUnformatted("Pictures and folders");
            for (size_t i = 0; i < s.Sources.size(); ++i)
            {
                ImGui::PushID(int(i));
                bool remove = ImGui::SmallButton("Remove");
                ImGui::SameLine();
                ImGui::TextWrapped("%s", s.Sources[i].c_str());
                ImGui::PopID();
                if (remove)
                {
                    s.Sources.erase(s.Sources.begin() + i);
                    changed = true;
                    break;
                }
            }
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##path", "Path under assets", &m_Source);
            if (ImGui::Button("Add") && !m_Source.empty())
            {
                s.Sources.push_back(m_Source);
                m_Source.clear();
                changed = true;
            }
            if (changed)
                m_History.Commit(WriteSpriteAtlas(s));
            ImGui::SameLine();
            if (ImGui::Button("Pack"))
                Save();
            for (auto& warning : m_Warnings)
                ImGui::TextWrapped("%s", warning.c_str());
        }
    };
} // namespace Kans
