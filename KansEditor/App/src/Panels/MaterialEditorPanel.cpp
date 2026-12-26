#include "../CaptureControls.h"
#include "UI/AssetChoiceRow.h"
#include "MaterialShaderDiagnostic.h"
#include "MaterialEditorPanel.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include <set>
#include <imgui.h>
#include "Kans3D/Asset/Importer/ImporterRegistry.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "UI/EditorIcons.h"
#include "UI/PropertyGrid.h"
#include "UI/NormalMapWarning.h"
#include "Kans3D/ImGui/EditorTheme.h"

namespace Kans
{
    namespace
    {
        bool LooksLikeColor(const std::string& name)
        {
            std::string lower(name);
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            for (const char* word : {"color", "colour", "tint", "albedo"})
                if (lower.find(word) != std::string::npos)
                    return true;
            return false;
        }

        std::filesystem::path Canonical(const std::filesystem::path& path)
        {
            std::error_code error;
            auto            result = std::filesystem::weakly_canonical(path, error);
            return error ? path.lexically_normal() : result;
        }

        MaterialSource DeclaredValues(MaterialSource source, const MaterialSchema& schema)
        {
            for (auto it = source.Parameters.begin(); it != source.Parameters.end();)
                it = std::any_of(schema.Parameters.begin(),
                                 schema.Parameters.end(),
                                 [&](const auto& p) { return p.Name == it->first; }) ?
                         std::next(it) :
                         source.Parameters.erase(it);
            for (auto it = source.Textures.begin(); it != source.Textures.end();)
                it = std::find(schema.Textures.begin(), schema.Textures.end(), it->first) != schema.Textures.end() ?
                         std::next(it) :
                         source.Textures.erase(it);
            return source;
        }

        bool TextureChanged(const MaterialSource& before, const MaterialSource& after, const std::string& slot)
        {
            if (before.Parent != after.Parent || before.Shader != after.Shader)
                return true;
            const auto a = before.Textures.find(slot);
            const auto b = after.Textures.find(slot);
            if (a == before.Textures.end() || b == after.Textures.end())
                return (a == before.Textures.end()) != (b == after.Textures.end());
            return a->second != b->second;
        }
    } // namespace

    void MaterialEditorPanel::Open(const std::filesystem::path& file)
    {
        m_Dirty  = false;
        m_File   = file;
        m_Source = {};
        m_Status.clear();
        m_Building = false;
        m_PendingTexture.reset();
        m_Thumbnails.clear();
        m_PreviewKey.clear();
        m_PreviewImage.reset();
        m_PreviewTexture  = 0;
        m_PreviewComplete = false;
        m_PreviewError.clear();
        auto bytes = ReadProductFile(file, 1024 * 1024);
        if (const auto* error = std::get_if<AssetError>(&bytes))
        {
            m_Status = error->Message;
            return;
        }
        const auto& data   = std::get<std::vector<std::byte>>(bytes);
        auto        parsed = ParseMaterialSource(data.data(), data.size());
        if (const auto* error = std::get_if<AssetError>(&parsed))
            m_Status = error->Message + " (saving replaces the file)";
        else
            m_Source = std::get<MaterialSource>(std::move(parsed));
        ResetHistory();
    }

    void MaterialEditorPanel::ResetHistory()
    {
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_CommittedText = SerializeMaterialSource(m_Source);
        m_SavedText     = m_CommittedText;
        m_Dirty         = false;
    }

    void MaterialEditorPanel::TrackEdits()
    {
        if (ImGui::IsAnyItemActive())
            return;
        const auto text = SerializeMaterialSource(m_Source);
        if (text != m_CommittedText)
        {
            m_UndoStack.push_back(std::move(m_CommittedText));
            if (m_UndoStack.size() > MaxHistory)
                m_UndoStack.erase(m_UndoStack.begin());
            m_RedoStack.clear();
            m_CommittedText = text;
        }
        m_Dirty = m_CommittedText != m_SavedText;
    }

    void MaterialEditorPanel::Undo()
    {
        TrackEdits(); // A pending edit becomes a step first.
        if (m_UndoStack.empty())
            return;
        m_RedoStack.push_back(std::move(m_CommittedText));
        m_CommittedText = std::move(m_UndoStack.back());
        m_UndoStack.pop_back();
        auto parsed = ParseMaterialSource(reinterpret_cast<const std::byte*>(m_CommittedText.data()),
                                          m_CommittedText.size());
        if (auto* source = std::get_if<MaterialSource>(&parsed))
        {
            if (m_PendingTexture && TextureChanged(m_Source, *source, m_PendingTexture->first))
                m_PendingTexture.reset();
            m_Source = std::move(*source);
        }
        m_Dirty = m_CommittedText != m_SavedText;
    }

    void MaterialEditorPanel::Redo()
    {
        TrackEdits();
        if (m_RedoStack.empty())
            return;
        m_UndoStack.push_back(std::move(m_CommittedText));
        m_CommittedText = std::move(m_RedoStack.back());
        m_RedoStack.pop_back();
        auto parsed = ParseMaterialSource(reinterpret_cast<const std::byte*>(m_CommittedText.data()),
                                          m_CommittedText.size());
        if (auto* source = std::get_if<MaterialSource>(&parsed))
        {
            if (m_PendingTexture && TextureChanged(m_Source, *source, m_PendingTexture->first))
                m_PendingTexture.reset();
            m_Source = std::move(*source);
        }
        m_Dirty = m_CommittedText != m_SavedText;
    }

    std::variant<std::filesystem::path, AssetError>
    MaterialEditorPanel::CreateSource(const std::filesystem::path& directory, const std::string& stem, AssetID parent)
    {
        for (int index = 0; index < 1000; ++index)
        {
            MaterialSource source;
            source.Parent = parent;
            source.Name = stem + (index ? std::to_string(index) : std::string());
            const auto file = directory / std::filesystem::u8path(source.Name + ".material");
            std::error_code error;
            if (std::filesystem::exists(file, error))
                continue;
            if (error)
                return AssetError {AssetErrorCode::IoError, "Cannot check " + file.u8string() + ". " + error.message()};
            if (auto failure = WriteEditorSource(file, SerializeMaterialSource(source), false))
                return *failure;
            return file;
        }
        return AssetError {AssetErrorCode::IoError, "All names for " + stem + " are taken. Choose another name."};
    }

    void MaterialEditorPanel::Create(const std::filesystem::path& directory, const std::string& stem)
    {
        if (m_Service && m_Service->IsReadOnly(directory))
        {
            m_Status = "Plugin content is read-only.";
            return;
        }
        auto created = CreateSource(directory, stem);
        if (const auto* error = std::get_if<AssetError>(&created))
        {
            m_Status = error->Message;
            return;
        }
        Open(std::get<std::filesystem::path>(created));
        if (m_Service)
        {
            auto refreshed = m_Service->RefreshSources();
            if (const auto* error = std::get_if<AssetError>(&refreshed))
                m_Status = "Created, but the project could not refresh. " + error->Message;
        }
    }

    std::string MaterialEditorPanel::ChoiceName(AssetID id) const
    {
        if (id == SixWaySmokeShaderID())
            return "Kans3D/SixWaySmoke";
        for (const auto& choice : m_Choices)
            if (choice.ID == id)
                return AssetChoiceImport::Get().Label(choice);
        return id.ToString();
    }

    const MaterialSchema* MaterialEditorPanel::Schema()
    {
        if (IsInstance() && !ParentEffective())
        {
            m_SchemaError = m_ParentError.empty() ? "Loading parent material..." : m_ParentError;
            return nullptr;
        }
        const AssetID shaderID = IsInstance() ? ParentEffective()->Shader : m_Source.Shader;
        if (IsStandardShader(shaderID))
        {
            if (!m_Schema || m_SchemaShader)
            {
                m_SchemaShader.reset();
                m_Schema = std::get<MaterialSchema>(DescribeMaterial(nullptr));
            }
            return &*m_Schema;
        }
        if (!m_Assets)
        {
            m_SchemaError = "Assets are not loaded yet.";
            return nullptr;
        }
        auto status = m_Assets->Request<ShaderDataAsset>(shaderID);
        if (status.Error)
        {
            m_SchemaError = status.Error->Message;
            return nullptr;
        }
        if (!status.IsReady())
        {
            m_SchemaError = "Loading shader...";
            return nullptr;
        }
        if (status.Asset != m_SchemaShader || !m_Schema)
        {
            m_SchemaShader = status.Asset;
            auto described = DescribeMaterial(&status.Asset->GetData());
            if (auto* error = std::get_if<AssetError>(&described))
            {
                m_Schema.reset();
                m_SchemaError = error->Message;
                return nullptr;
            }
            m_Schema = std::get<MaterialSchema>(std::move(described));
        }
        return m_Schema ? &*m_Schema : nullptr;
    }

    void MaterialEditorPanel::DrawParameter(const MaterialParameterInfo& parameter, const MaterialSchema& schema)
    {
        std::vector<double> values;
        const bool          instance   = IsInstance();
        const bool          overridden = m_Source.Parameters.count(parameter.Name) > 0;
        const auto*         parent     = instance ? ParentEffective() : nullptr;
        if (const auto found = m_Source.Parameters.find(parameter.Name); found != m_Source.Parameters.end())
            values = found->second;
        else if (parent && parent->Parameters.count(parameter.Name))
            values = parent->Parameters.at(parameter.Name);
        else if (const auto fallback = schema.Defaults.find(parameter.Name); fallback != schema.Defaults.end())
            values = fallback->second;
        values.resize(parameter.ValueCount(), 0.0);

        using Hint            = ShaderParameterHint::Kind;
        const auto hint       = parameter.Hint ? std::optional<Hint>(parameter.Hint->Type) : std::nullopt;
        const bool toggle     = hint == Hint::Toggle || (!hint && parameter.Type == ShaderUniformType::Boolean);
        const bool floating   = parameter.Type == ShaderUniformType::Float;
        const auto chunks     = parameter.ArrayCount * parameter.Columns;
        const int  width      = static_cast<int>(parameter.Components);
        // Without a hint, color-named vec3/vec4 floats get a color picker.
        const bool color = chunks == 1 && floating && width >= 3 &&
                           (hint == Hint::Color || (!hint && LooksLikeColor(parameter.Name)));

        bool changed = false, reset = false;
        ImGui::PushID(parameter.Name.c_str());
        // One grid row per array element / matrix column: the label on the left, the value in the value column.
        for (uint32_t chunk = 0; chunk < chunks; ++chunk)
        {
            std::string label = parameter.Name;
            if (parameter.ArrayCount > 1)
                label += "[" + std::to_string(chunk / parameter.Columns) + "]";
            if (parameter.Columns > 1)
                label += " col " + std::to_string(chunk % parameter.Columns);
            double* slice = values.data() + size_t(chunk) * width;
            ImGui::PushID(static_cast<int>(chunk));
            if (!PropertyGrid::Row(label.c_str()))
            {
                ImGui::PopID();
                continue;
            }
            if (instance)
            {
                // The marker leads the value cell; clicking it on any row resets the whole parameter.
                reset |= OverrideMarker(overridden);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-FLT_MIN);
            }
            // Inherited values are dimmed; editing one makes it an override.
            if (instance && !overridden)
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.6f);
            if (toggle)
            {
                for (int i = 0; i < width; ++i)
                {
                    bool flag = floating ? slice[i] >= 0.5 : slice[i] != 0.0;
                    ImGui::PushID(i);
                    if (ImGui::Checkbox("##flag", &flag))
                    {
                        slice[i] = flag ? 1.0 : 0.0;
                        changed  = true;
                    }
                    ImGui::PopID();
                    if (i + 1 != width)
                        ImGui::SameLine();
                }
            }
            else if (floating)
            {
                float f[4] = {};
                for (int i = 0; i < width; ++i)
                    f[i] = static_cast<float>(slice[i]);
                bool edited = false;
                if (color)
                    edited = width == 4 ? ImGui::ColorEdit4("##value", f, ImGuiColorEditFlags_Float) :
                                          ImGui::ColorEdit3("##value", f, ImGuiColorEditFlags_Float);
                else if (hint == Hint::Range)
                {
                    const float lower = float(parameter.Hint->Min), upper = float(parameter.Hint->Max);
                    if (IsStandardShader(m_Source.Shader) && parameter.Name == "SubsurfaceScale")
                        edited = ImGui::SliderFloat("##value", f, .0001f, 1.f, "%.5f m", ImGuiSliderFlags_Logarithmic);
                    else
                        edited = ImGui::SliderScalarN("##value", ImGuiDataType_Float, f, width, &lower, &upper);
                    if (ImGui::IsItemHovered() && IsStandardShader(m_Source.Shader) &&
                        parameter.Name.substr(0, 10) == "Subsurface")
                        ImGui::SetTooltip("Path traced diffuse only. Weight times map red. Metal removes diffuse.\n"
                                          "Coat and sheen stay on top. Enabled thin Transmission takes priority.\n"
                                          "Radius RGB times Scale gives mean free paths in metres, independent of object scale.\n"
                                          "Masked and transparent materials use local diffuse. Positive anisotropy favours forward scattering.");
                }
                else
                    edited = ImGui::DragScalarN("##value", ImGuiDataType_Float, f, width, 0.01f);
                if (edited)
                    for (int i = 0; i < width; ++i)
                        slice[i] = f[i];
                changed |= edited;
            }
            else
            {
                const bool signedValue = parameter.Type == ShaderUniformType::Signed;
                int32_t    s[4]        = {};
                uint32_t   u[4]        = {};
                for (int i = 0; i < width; ++i)
                {
                    s[i] = static_cast<int32_t>(slice[i]);
                    u[i] = static_cast<uint32_t>(std::max(0.0, slice[i]));
                }
                void*            data = signedValue ? static_cast<void*>(s) : static_cast<void*>(u);
                const ImGuiDataType type = signedValue ? ImGuiDataType_S32 : ImGuiDataType_U32;
                bool                edited;
                if (hint == Hint::Range)
                {
                    const int32_t  smin = int32_t(parameter.Hint->Min), smax = int32_t(parameter.Hint->Max);
                    const uint32_t umin = uint32_t(std::max(0.0, parameter.Hint->Min)),
                                   umax = uint32_t(std::max(0.0, parameter.Hint->Max));
                    edited = ImGui::SliderScalarN("##value",
                                                  type,
                                                  data,
                                                  width,
                                                  signedValue ? static_cast<const void*>(&smin) : &umin,
                                                  signedValue ? static_cast<const void*>(&smax) : &umax);
                }
                else
                    edited = ImGui::DragScalarN("##value", type, data, width, 0.1f);
                if (edited)
                    for (int i = 0; i < width; ++i)
                        slice[i] = signedValue ? double(s[i]) : double(u[i]);
                changed |= edited;
            }
            if (instance && !overridden)
                ImGui::PopStyleVar();
            ImGui::PopID();
        }
        ImGui::PopID();
        if (reset)
        {
            m_Source.Parameters.erase(parameter.Name);
            m_Dirty = true;
            return;
        }
        if (changed)
        {
            m_Source.Parameters[parameter.Name] = std::move(values);
            m_Dirty                             = true;
        }
    }

    void MaterialEditorPanel::SetTexture(const std::string& slot, AssetID texture)
    {
        // Choosing even the current value supersedes the file waiting for this slot.
        if (m_PendingTexture && m_PendingTexture->first == slot)
            m_PendingTexture.reset();
        auto found = m_Source.Textures.find(slot);
        if (texture.IsValid() ? found != m_Source.Textures.end() && found->second == texture :
                                found == m_Source.Textures.end())
            return;
        if (texture.IsValid() || IsInstance())
            m_Source.Textures[slot] = texture; // An instance's empty entry clears the inherited texture.
        else
            m_Source.Textures.erase(slot);
        m_Dirty = true;
    }

    void MaterialEditorPanel::DrawThumbnail(AssetID texture, float size)
    {
        Thumbnail* thumbnail = nullptr;
        if (texture.IsValid() && m_Assets)
        {
            auto  status = m_Assets->Request<TextureAsset>(texture);
            auto& entry  = m_Thumbnails[texture];
            if (status.IsReady() && status.Asset != entry.Source)
            {
                entry.Source  = status.Asset;
                auto uploaded = Texture2D::CreateFromProduct(status.Asset->GetData());
                entry.Texture =
                    std::holds_alternative<Ref<Texture2D>>(uploaded) ? std::get<Ref<Texture2D>>(uploaded) : nullptr;
            }
            if (entry.Texture)
                thumbnail = &entry;
        }
        if (!thumbnail)
        {
            ImGui::Button(texture.IsValid() ? "..." : "-", {size, size});
            return;
        }
        // Uploads store the image bottom row first (OpenGL convention).
        const ImVec2 uv0(0, 1), uv1(1, 0);
        const auto   id = (ImTextureID)(uintptr_t)thumbnail->Texture->GetImGuiTextureID();
        ImGui::Image(id, {size, size}, uv0, uv1);
        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            const float width  = float(thumbnail->Texture->GetWidth());
            const float height = float(thumbnail->Texture->GetHeight());
            const float scale  = std::min(256.0f / std::max(width, height), 1.0f);
            ImGui::Image(id, {width * scale, height * scale}, uv0, uv1);
            ImGui::Text("%s", ChoiceName(texture).c_str());
            ImGui::TextDisabled("%u x %u", thumbnail->Texture->GetWidth(), thumbnail->Texture->GetHeight());
            ImGui::EndTooltip();
        }
    }

    void MaterialEditorPanel::DrawTexture(const std::string& name)
    {
        const auto      found      = m_Source.Textures.find(name);
        const bool      instance   = IsInstance();
        const bool      overridden = found != m_Source.Textures.end();
        AssetID         current    = overridden ? found->second : AssetID {};
        if (instance && !overridden)
            if (const auto* parent = ParentEffective())
                if (const auto inherited = parent->Textures.find(name); inherited != parent->Textures.end())
                    current = inherited->second;

        ImGui::PushID(name.c_str());
        // A grid row: the slot name in the label column; a small thumbnail and the picker in the value column.
        if (!PropertyGrid::Row(name.c_str()))
        {
            ImGui::PopID();
            return;
        }
        if (instance)
        {
            if (OverrideMarker(overridden))
            {
                if (m_PendingTexture && m_PendingTexture->first == name)
                    m_PendingTexture.reset();
                m_Source.Textures.erase(name);
                m_Dirty = true;
                ImGui::PopID();
                return;
            }
            ImGui::SameLine();
        }
        if (instance && !overridden)
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.6f);
        ImGui::BeginGroup();
        DrawThumbnail(current, ImGui::GetFrameHeight());
        ImGui::SameLine();
        const bool pending = m_PendingTexture && m_PendingTexture->first == name;
        const std::string preview =
            pending ? "Importing..." : current.IsValid() ? ChoiceName(current) : std::string("(none)");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##texture", preview.c_str(), ImGuiComboFlags_HeightLarge))
        {
            Picker::Filter();
            std::vector<const EditorAssetChoice*> matches;
            for (const auto& choice : m_Choices)
                if (choice.Type == AssetType::Texture && Picker::Matches(choice.Name))
                    matches.push_back(&choice);
            if (Picker::None("(none)", !current.IsValid()))
                SetTexture(name, {});
            // Only visible rows load thumbnails.
            constexpr float  Row = 28.0f;
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(matches.size()), Row + ImGui::GetStyle().ItemSpacing.y);
            if (!matches.empty())
                clipper.IncludeItemByIndex(0); // Enter picks it also while the list is scrolled.
            while (clipper.Step())
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                {
                    const auto& choice = *matches[i];
                    ImGui::PushID(i);
                    const float start = ImGui::GetCursorPosX();
                    if (Picker::Row("##choice", choice.ID == current, ImGuiSelectableFlags_AllowOverlap, {0, Row}))
                    {
                        AssetChoiceImport::Get().Use(choice);
                        SetTexture(name, choice.ID);
                    }
                    // Thumbnail and name are drawn over the selectable row.
                    ImGui::SameLine(start);
                    DrawThumbnail(choice.ID, Row);
                    ImGui::SameLine();
                    ImGui::AlignTextToFramePadding();
                    if (choice.Imported)
                        ImGui::TextUnformatted(choice.Name.c_str());
                    else
                        ImGui::TextDisabled("%s", AssetChoiceImport::Get().Label(choice).c_str());
                    ImGui::PopID();
                }
            if (matches.empty())
                ImGui::TextDisabled("No textures match.");
            ImGui::EndCombo();
        }
        ImGui::EndGroup();
        if (instance && !overridden)
            ImGui::PopStyleVar();

        // Drop an image from the content browser on the row.
        if (ImGui::BeginDragDropTarget())
        {
            if (const auto* payload = ImGui::AcceptDragDropPayload("asset_payload"))
                AssignDroppedFile(name,
                                  std::filesystem::u8path(std::string(
                                      static_cast<const char*>(payload->Data), size_t(payload->DataSize))));
            ImGui::EndDragDropTarget();
        }
        const auto& shader   = m_SchemaShader ? m_SchemaShader->GetData() : GetStandardShader();
        const auto  fallback = shader.TextureFallbacks.find(name);
        if (fallback != shader.TextureFallbacks.end() && fallback->second == ShaderTextureFallback::Normal)
            Widgets::NormalMapWarning(m_Assets, m_Service, current);
        ImGui::PopID();
    }

    void MaterialEditorPanel::AssignDroppedFile(const std::string& slot, const std::filesystem::path& file)
    {
        const auto dropped = Canonical(file);
        for (const auto& choice : m_Choices)
            if (choice.Type == AssetType::Texture && choice.SourcePath == dropped)
            {
                AssetChoiceImport::Get().Use(choice);
                SetTexture(slot, choice.ID);
                return;
            }
        if (!m_Service)
            return;
        const auto findSource = [&]() -> std::optional<SourceAssetMetadata> {
            auto sources = m_Service->GetSources();
            if (!std::holds_alternative<std::vector<SourceAssetMetadata>>(sources))
                return std::nullopt;
            const auto& root = m_Service->GetConfig().AssetDirectory;
            for (const auto& source : std::get<std::vector<SourceAssetMetadata>>(sources))
                if (source.Exists && Canonical(m_Service->ResolveSourcePath(source.Path)) == dropped)
                    return source;
            return std::nullopt;
        };
        auto source = findSource();
        if (!source)
        {
            (void)m_Service->RefreshSources();
            source = findSource();
        }
        if (!source)
        {
            m_Status = file.filename().u8string() + " is not a project asset.";
            return;
        }
        const auto registry = CreateDefaultImporterRegistry();
        const auto importer = std::get<ImporterRegistry>(registry).Resolve(file, source->Import.Importer);
        if (std::holds_alternative<AssetError>(importer) ||
            std::get<RegisteredImporter>(importer).Name != "TextureImporter")
        {
            m_Status = file.filename().u8string() + " is not a texture.";
            return;
        }
        AssetBuildOptions options;
        options.Target = EditorAssetTarget;
        auto started   = m_Service->Start(source->sourceAssetID, options);
        if (const auto* error = std::get_if<AssetError>(&started))
        {
            m_Status = "Cannot import " + file.filename().u8string() + ": " + error->Message;
            return;
        }
        m_PendingTexture = std::make_pair(slot, source->sourceAssetID);
        m_Status.clear(); // The pending slot shows the import progress.
    }

    void MaterialEditorPanel::FinishPendingTexture()
    {
        if (!m_PendingTexture || !m_Service)
            return;
        auto snapshot = m_Service->GetSnapshot();
        const auto* status = std::get_if<EditorAssetImportSnapshot>(&snapshot);
        if (!status || status->State == EditorAssetImportState::Building)
            return;
        const auto [slot, source] = *m_PendingTexture;
        // The editor refreshes the asset choices when the build completes.
        for (const auto& choice : m_Choices)
            if (choice.Type == AssetType::Texture && choice.ID.GetSourceID() == source)
            {
                SetTexture(slot, choice.ID);
                m_Status = "Texture imported.";
                return;
            }
        if (status->Source == source && status->State != EditorAssetImportState::Succeeded)
        {
            m_PendingTexture.reset();
            m_Status = status->Error ? "Texture import failed: " + status->Error->Message :
                                       std::string("Texture import did not finish.");
        }
    }

    bool MaterialEditorPanel::Save()
    {
        if (m_Service && m_Service->IsReadOnly(m_File))
        {
            m_Status = "Plugin content is read-only.";
            return false;
        }
        // A failed write must keep the previous shader's values and undo history intact.
        const auto* schema = Schema();
        auto        sourceToSave = schema ? DeclaredValues(m_Source, *schema) : m_Source;
        auto        text = SerializeMaterialSource(sourceToSave);
        if (auto error = WriteEditorSource(m_File, text))
        {
            m_Status = error->Message;
            return false;
        }
        m_Source = std::move(sourceToSave);
        TrackEdits();
        m_SavedText = std::move(text);
        m_Dirty     = false;
        if (!m_Service)
            return true;
        const auto findSource = [&]() -> std::optional<SourceAssetID> {
            auto sources = m_Service->GetSources();
            if (!std::holds_alternative<std::vector<SourceAssetMetadata>>(sources))
                return std::nullopt;
            const auto  file = Canonical(m_File);
            const auto& root = m_Service->GetConfig().AssetDirectory;
            for (const auto& source : std::get<std::vector<SourceAssetMetadata>>(sources))
                if (source.Exists && Canonical(m_Service->ResolveSourcePath(source.Path)) == file)
                    return source.sourceAssetID;
            return std::nullopt;
        };
        auto source = findSource();
        if (!source)
        {
            (void)m_Service->RefreshSources();
            source = findSource();
        }
        if (!source)
        {
            m_Status = "Saved, but the file is not a project asset.";
            return true;
        }
        AssetBuildOptions options;
        options.Target            = EditorAssetTarget;
        options.RebuildDependents = true; // Instances of this material update too.
        auto started              = m_Service->Start(*source, options);
        if (const auto* error = std::get_if<AssetError>(&started))
            m_Status = "Saved; build not started: " + error->Message;
        else
        {
            m_Status   = "Building...";
            m_Building = true;
        }
        return true;
    }

    bool MaterialEditorPanel::OverrideMarker(bool overridden)
    {
        ImGui::AlignTextToFramePadding(); // On the line of the label and of the value's text.
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              overridden ? ImVec4(0.35f, 0.7f, 1.0f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        const bool clicked = ImGui::SmallButton(overridden ? ICON_FA_CIRCLE "##override" : ICON_FA_CIRCLE_DOT "##override") &&
                             overridden;
        ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(overridden ? "Overridden. Click to use the parent's value." :
                                           "Inherited from the parent. Edit to override.");
        return clicked;
    }

    const MaterialSource* MaterialEditorPanel::ParentEffective()
    {
        if (!IsInstance() || !m_Assets)
            return nullptr;
        if (m_ParentFor != m_Source.Parent)
        {
            m_ParentFor = m_Source.Parent;
            m_ParentAsset.reset();
            m_ParentShaderAsset.reset();
            m_ParentEffective.reset();
            m_ParentError.clear();
        }
        const auto material = m_Assets->Request<MaterialDataAsset>(m_Source.Parent);
        if (material.Error)
        {
            m_ParentError = "Parent material: " + material.Error->Message;
            m_ParentEffective.reset();
            return nullptr;
        }
        if (!material.IsReady())
            return m_ParentEffective ? &*m_ParentEffective : nullptr; // Keep showing the last values while it reloads.
        const auto&                data   = material.Asset->GetData();
        const ShaderData*          shader = &GetStandardShader();
        Ref<const ShaderDataAsset> shaderAsset;
        if (!IsStandardShader(data.Shader))
        {
            const auto status = m_Assets->Request<ShaderDataAsset>(data.Shader);
            if (status.Error)
            {
                m_ParentError = "Parent shader: " + status.Error->Message;
                m_ParentEffective.reset();
                return nullptr;
            }
            if (!status.IsReady())
                return m_ParentEffective ? &*m_ParentEffective : nullptr;
            shaderAsset = status.Asset;
            shader      = &status.Asset->GetData();
        }
        if (material.Asset != m_ParentAsset || shaderAsset != m_ParentShaderAsset || !m_ParentEffective)
        {
            m_ParentAsset       = material.Asset;
            m_ParentShaderAsset = shaderAsset;
            auto effective      = EditableMaterial(data, *shader);
            if (const auto* error = std::get_if<AssetError>(&effective))
            {
                m_ParentError = "Parent material: " + error->Message;
                m_ParentEffective.reset();
            }
            else
            {
                m_ParentEffective = std::get<MaterialSource>(std::move(effective));
                m_ParentError.clear();
            }
        }
        return m_ParentEffective ? &*m_ParentEffective : nullptr;
    }

    void MaterialEditorPanel::DrawParent()
    {
        const std::string current = IsInstance() ? ChoiceName(m_Source.Parent) : std::string("None");
        if (!PropertyGrid::Row("Parent"))
            return;
        if (ImGui::BeginCombo("##parent", current.c_str(), ImGuiComboFlags_HeightLarge))
        {
            if (ImGui::Selectable("None", !IsInstance()) && IsInstance())
            {
                // Becoming standalone keeps the current effective values.
                if (const auto* parent = ParentEffective())
                {
                    const ShaderData* shader = m_SchemaShader && !IsStandardShader(parent->Shader) ?
                                                   &m_SchemaShader->GetData() :
                                                   nullptr;
                    auto effective = ApplyMaterialOverrides(*parent, m_Source, shader);
                    if (auto* source = std::get_if<MaterialSource>(&effective))
                    {
                        source->Name = m_Source.Name;
                        m_PendingTexture.reset();
                        m_Source     = std::move(*source);
                        m_Dirty      = true;
                    }
                    else
                        m_Status = std::get<AssetError>(effective).Message;
                }
                else
                    m_Status = "The parent is not loaded; cannot keep its values.";
            }
            for (const auto& choice : m_Choices)
            {
                if (choice.Type != AssetType::Material || choice.ID == m_Source.Parent)
                    continue;
                if (AssetChoiceRow(choice, false))
                {
                    // An instance stores only overrides: start from none.
                    m_PendingTexture.reset();
                    m_Source.Parent = choice.ID;
                    m_Source.Shader = {};
                    m_Source.Parameters.clear();
                    m_Source.Textures.clear();
                    m_Source.RenderOverrides = {};
                    m_Dirty                  = true;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(IsInstance() ? "Values not overridden here come from this material." :
                                             "Choose a material to make this an instance of it.");
        if (IsInstance() && !m_ParentError.empty() && PropertyGrid::Row(""))
        {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored({0.95f, 0.38f, 0.35f, 1.0f}, "%s", m_ParentError.c_str());
            ImGui::PopTextWrapPos();
        }
    }

    void MaterialEditorPanel::DrawParameters(const MaterialSchema& schema)
    {
        if (schema.Parameters.empty() && schema.Textures.empty())
        {
            ImGui::TextDisabled("This shader has no material parameters.");
            return;
        }
        const auto drawMember = [&](const std::string& name) {
            for (const auto& parameter : schema.Parameters)
                if (parameter.Name == name)
                {
                    DrawParameter(parameter, schema);
                    return;
                }
            if (std::find(schema.Textures.begin(), schema.Textures.end(), name) != schema.Textures.end())
                DrawTexture(name);
        };
        // Each group the Shader declares is a grid group (heading band, rows with the labels on the left).
        std::set<std::string> grouped;
        for (const auto& group : schema.Groups)
        {
            for (const auto& member : group.Members)
                grouped.insert(member);
            if (PropertyGrid::BeginGroup(group.Name.c_str()))
            {
                for (const auto& member : group.Members)
                    drawMember(member);
                PropertyGrid::EndGroup();
            }
        }
        // Whatever the Shader does not group: all of it for shaders without groups.
        std::vector<std::string> rest;
        for (const auto& parameter : schema.Parameters)
            if (!grouped.count(parameter.Name))
                rest.push_back(parameter.Name);
        const size_t parameters = rest.size();
        for (const auto& texture : schema.Textures)
            if (!grouped.count(texture))
                rest.push_back(texture);
        // The rest: "Other" after the Shader's groups; without groups, its parameters, then its textures.
        const auto drawGroup = [&](const char* title, size_t begin, size_t end) {
            if (begin == end || !PropertyGrid::BeginGroup(title))
                return;
            for (size_t i = begin; i < end; ++i)
                drawMember(rest[i]);
            PropertyGrid::EndGroup();
        };
        // In an ID scope of their own: a Shader may name one of its groups "Other" too.
        ImGui::PushID("##generated");
        if (!schema.Groups.empty())
            drawGroup("Other", 0, rest.size());
        else
        {
            drawGroup("Parameters", 0, parameters);
            drawGroup("Textures", parameters, rest.size());
        }
        ImGui::PopID();
    }

    void MaterialEditorPanel::DrawPreview()
    {
        if (!m_Preview)
            return;
        const auto* schema = Schema();
        if (!schema)
            m_PreviewComplete = false;
        // As large as the panel allows (above the shape buttons); drawn again after a frame without it (another
        // document's preview shares the renderer's target).
        const float buttons = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
        const float side    = std::floor(std::clamp(std::min(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y - buttons), 64.0f, 1024.0f));
        if (m_PreviewDrawnFrame != ImGui::GetFrameCount() - 1)
            m_PreviewKey.clear();
        m_PreviewDrawnFrame = ImGui::GetFrameCount();
        // Re-render when the edited source, the view or the Shader asset changes, and
        // until every texture has loaded.
        const auto key = SerializeMaterialSource(m_Source) + "|" + std::to_string(int(m_PreviewShape)) + "|" +
                         std::to_string(m_PreviewRotation.x) + "|" + std::to_string(m_PreviewRotation.y) + "|" +
                         std::to_string(side) + "|" + std::to_string(uintptr_t(m_SchemaShader.get())) + "|" +
                         std::to_string(uintptr_t(m_ParentAsset.get()));
        if (key != m_PreviewKey || !m_PreviewComplete)
        {
            const ShaderData* shader    = nullptr;
            const auto*       parent    = IsInstance() ? ParentEffective() : nullptr;
            const AssetID     shaderID  = parent ? parent->Shader : m_Source.Shader;
            bool              ready     = schema && (!IsInstance() || parent);
            if (ready && !IsStandardShader(shaderID))
            {
                ready  = m_SchemaShader && m_Schema;
                shader = ready ? &m_SchemaShader->GetData() : nullptr;
            }
            if (ready)
            {
                // Keep other shaders' values in the editable source and undo snapshots.
                // Only the selected shader's declarations participate in validation/preview.
                const auto                               source    = DeclaredValues(m_Source, *schema);
                std::variant<MaterialSource, AssetError> effective = source;
                if (parent)
                    effective = ApplyMaterialOverrides(*parent, source, shader);
                auto resolved = std::holds_alternative<AssetError>(effective) ?
                                    std::variant<MaterialData, AssetError>(std::get<AssetError>(effective)) :
                                    ResolveMaterialSource(std::get<MaterialSource>(effective), shader);
                if (const auto* error = std::get_if<AssetError>(&resolved))
                {
                    m_PreviewError    = error->Message;
                    m_PreviewComplete = true; // Nothing to wait for until the source changes.
                }
                else
                {
                    MaterialPreviewOptions options;
                    options.Size      = {uint32_t(side), uint32_t(side)};
                    options.Shape     = m_PreviewShape;
                    options.Rotation  = m_PreviewRotation;
                    const auto result = m_Preview->RenderImage(std::get<MaterialData>(resolved), shader, options);
                    m_PreviewImage    = result.Target;
                    m_PreviewComplete = result.Complete || !result.Target;
                    m_PreviewError.clear();
                }
                m_PreviewKey = key;
            }
        }

        // Centered square; dragging it rotates the shape.
        CaptureControls::AssetPending |= !m_PreviewComplete && m_Preview != nullptr;
        const float  indent = (ImGui::GetContentRegionAvail().x - side) * 0.5f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(indent, 0.0f));
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##Preview", {side, side});
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f))
        {
            const ImVec2 delta = ImGui::GetIO().MouseDelta;
            m_PreviewRotation.x += delta.x * 0.01f;
            m_PreviewRotation.y = std::clamp(m_PreviewRotation.y + delta.y * 0.01f, -1.5f, 1.5f);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Drag to rotate. Shows unsaved changes.");
        ImDrawList* draw = ImGui::GetWindowDrawList();
        // Export on every use, including cached previews. The UI frame retains this
        // image/descriptor through GPU completion even if another draw resizes the target.
        m_PreviewTexture =
            m_PreviewImage ? m_Preview->GetViewTarget().GetDevice()->GetImGuiTextureID(m_PreviewImage) : 0;
        if (m_PreviewTexture)
            draw->AddImage(
                static_cast<ImTextureID>(uintptr_t(m_PreviewTexture)), at, {at.x + side, at.y + side}, {0, 1}, {1, 0});
        else
            draw->AddRectFilled(at, {at.x + side, at.y + side}, IM_COL32(40, 40, 40, 255));
        if (!m_PreviewError.empty() || !m_PreviewComplete)
        {
            const char* note = m_PreviewError.empty() ? "Loading..." : "Preview unavailable";
            draw->AddText({at.x + 6.0f, at.y + 4.0f}, IM_COL32(230, 230, 230, 200), note);
        }
        if (!m_PreviewError.empty() && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", m_PreviewError.c_str());

        // Shape choice under the image.
        const struct
        {
            MaterialPreviewShape Shape;
            const char*          Name;
        } shapes[] = {{MaterialPreviewShape::Sphere, "Sphere"},
                      {MaterialPreviewShape::Cube, "Cube"},
                      {MaterialPreviewShape::Plane, "Plane"}};
        const float width = (side - 2.0f * ImGui::GetStyle().ItemSpacing.x) / 3.0f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(indent, 0.0f));
        for (const auto& shape : shapes)
        {
            if (shape.Shape != shapes[0].Shape)
                ImGui::SameLine();
            const bool active = m_PreviewShape == shape.Shape;
            if (active)
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button(shape.Name, {width, 0.0f}))
                m_PreviewShape = shape.Shape;
            if (active)
                ImGui::PopStyleColor();
        }
        ImGui::Spacing();
    }

    void MaterialEditorPanel::DrawRenderState()
    {
        // An instance edits a copy of its effective state; changed fields become overrides.
        const bool          instance = IsInstance();
        const auto*         parent   = instance ? ParentEffective() : nullptr;
        MaterialRenderState effective = parent ? parent->Render : m_Source.Render;
        bool                any       = false;
        if (instance)
        {
            const auto& overrides = m_Source.RenderOverrides;
            if (overrides.AlphaMode)
                effective.AlphaMode = *overrides.AlphaMode;
            if (overrides.AlphaCutoff)
                effective.AlphaCutoff = *overrides.AlphaCutoff;
            if (overrides.DoubleSided)
                effective.DoubleSided = *overrides.DoubleSided;
            if (overrides.TemporalResponse)
                effective.TemporalResponse = *overrides.TemporalResponse;
            any = overrides.AlphaMode || overrides.AlphaCutoff || overrides.DoubleSided || overrides.TemporalResponse;
        }
        // "Use parent's" sits at the right end of the group heading.
        const char* useParent = "Use parent's";
        const float buttonWidth =
            ImGui::CalcTextSize(useParent).x + ImGui::GetStyle().FramePadding.x * 2.0f + EditorTheme::Px(4.0f);
        if (any)
            PropertyGrid::SetNextGroupTrailer(buttonWidth);
        const bool open = PropertyGrid::BeginGroup("Rendering");
        ImVec2     headingMin, headingMax;
        if (any && PropertyGrid::LastGroupHeading(headingMin, headingMax))
        {
            const ImVec2 cursor = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos({headingMax.x - buttonWidth + EditorTheme::Px(4.0f),
                                       headingMin.y + (headingMax.y - headingMin.y - ImGui::GetTextLineHeight()) * 0.5f});
            if (ImGui::SmallButton(useParent))
            {
                m_Source.RenderOverrides = {};
                m_Dirty                  = true;
            }
            ImGui::SetCursorScreenPos(cursor);
        }
        if (!open)
            return;
        const MaterialRenderState before = effective;
        auto&                     render = instance ? effective : m_Source.Render;
        const struct
        {
            MaterialAlphaMode Mode;
            const char*       Name;
            const char*       Help;
        } modes[] = {
            {MaterialAlphaMode::Opaque, "Opaque", "Alpha is ignored."},
            {MaterialAlphaMode::Mask,
             "Cutout",
             "Pixels with alpha below the cutoff are discarded (foliage, hair cards)."},
            {MaterialAlphaMode::Blend,
             "Transparent",
             "Blended over what is behind, drawn after opaque parts from far to near (glass, fades)."},
            {MaterialAlphaMode::Additive, "Additive", "Adds color weighted by alpha."},
            {MaterialAlphaMode::Premultiplied, "Premultiplied", "Uses color already multiplied by alpha."},
            {MaterialAlphaMode::Dithered,
             "Dithered",
             "Order-independent transparency: alpha becomes coverage (MSAA) or a fixed dither pattern, and "
             "depth is written (overlapping hair and face parts; Blender Eevee's \"Dithered\")."},
        };
        const auto* current = &modes[0];
        for (const auto& mode : modes)
            if (mode.Mode == render.AlphaMode)
                current = &mode;
        if (PropertyGrid::Row("Alpha mode") && ImGui::BeginCombo("##alphaMode", current->Name))
        {
            for (const auto& mode : modes)
            {
                if (ImGui::Selectable(mode.Name, mode.Mode == render.AlphaMode))
                {
                    render.AlphaMode = mode.Mode;
                    m_Dirty          = true;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", mode.Help);
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s%s",
                              current->Help,
                              !IsStandardShader(m_Source.Shader) && render.AlphaMode != MaterialAlphaMode::Opaque ?
                                  "\nCustom shaders apply it through KansAlphaClip / KansOutputAlpha "
                                  "(#include <Kans3D/Alpha.glsl>)." :
                                  "");
        if (render.AlphaMode == MaterialAlphaMode::Mask && PropertyGrid::Row("Alpha cutoff") &&
            ImGui::SliderFloat("##alphaCutoff", &render.AlphaCutoff, 0.0f, 1.0f, "%.2f"))
        {
            render.AlphaCutoff = std::clamp(render.AlphaCutoff, 0.0f, 1.0f);
            m_Dirty            = true;
        }
        if (PropertyGrid::Row("Double-sided") && ImGui::Checkbox("##doubleSided", &render.DoubleSided))
            m_Dirty = true;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Draw back faces too, lit with the flipped normal (leaves, cloth, thin planes).");
        // How TAA (FSR 3.1) treats this material's pixels; other anti-aliasing modes ignore it.
        const struct
        {
            MaterialTemporalResponse Response;
            const char*              Name;
            const char*              Help;
        } responses[] = {
            {MaterialTemporalResponse::Default,
             "Default",
             "Full temporal history for opaque pixels; transparent and additive modes still derive reactivity from "
             "their alpha."},
            {MaterialTemporalResponse::Reactive,
             "Reactive",
             "Transparent or fast-changing pixels: less history is used, so they do not smear or ghost."},
            {MaterialTemporalResponse::Composition,
             "Composition",
             "Animated or shader-driven content such as screens and scrolling textures, whose look changes "
             "without the surface moving."},
        };
        const auto* response = &responses[0];
        for (const auto& entry : responses)
            if (entry.Response == render.TemporalResponse)
                response = &entry;
        if (PropertyGrid::Row("Temporal response") && ImGui::BeginCombo("##temporalResponse", response->Name))
        {
            for (const auto& entry : responses)
            {
                if (ImGui::Selectable(entry.Name, entry.Response == render.TemporalResponse))
                {
                    render.TemporalResponse = entry.Response;
                    m_Dirty                 = true;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", entry.Help);
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("How TAA (FSR 3.1) treats these pixels: %s\n\n"
                              "Reactive: transparent or fast-changing pixels, so less history is used.\n"
                              "Composition: animated or shader-driven content such as screens and scrolling "
                              "textures.",
                              response->Name);
        if (instance)
        {
            auto& overrides = m_Source.RenderOverrides;
            if (render.TemporalResponse != before.TemporalResponse)
                overrides.TemporalResponse = render.TemporalResponse;
            if (render.AlphaMode != before.AlphaMode)
                overrides.AlphaMode = render.AlphaMode;
            if (render.AlphaCutoff != before.AlphaCutoff)
                overrides.AlphaCutoff = render.AlphaCutoff;
            if (render.DoubleSided != before.DoubleSided)
                overrides.DoubleSided = render.DoubleSided;
        }
        DrawPasses(instance, parent);
        PropertyGrid::EndGroup();
    }

    void MaterialEditorPanel::DrawPasses(bool instance, const MaterialSource* parent)
    {
        // Additional passes declared by the shader (e.g. an outline hull); a material can switch
        // them off. An instance can switch off more, not re-enable what its parent disabled.
        if (!m_SchemaShader || m_SchemaShader->GetData().Passes.empty())
            return;
        const auto& passes = m_SchemaShader->GetData().Passes;
        const auto  listed = [](const std::vector<std::string>& names, const std::string& name) {
            return std::find(names.begin(), names.end(), name) != names.end();
        };
        // A group inside Rendering.
        if (!PropertyGrid::BeginGroup("Shader passes"))
            return;
        for (const auto& pass : passes)
        {
            // The shadow pass follows Receive/Cast settings, not this list.
            if (pass.Tag == "ShadowCaster")
                continue;
            const bool inherited = instance && parent && listed(parent->DisabledPasses, pass.Name);
            bool       enabled   = !inherited && !listed(m_Source.DisabledPasses, pass.Name);
            ImGui::PushID(pass.Name.c_str());
            if (!PropertyGrid::Row(pass.Name.c_str()))
            {
                ImGui::PopID();
                continue;
            }
            ImGui::BeginDisabled(inherited);
            if (ImGui::Checkbox("##enabled", &enabled))
            {
                auto& disabled = m_Source.DisabledPasses;
                if (enabled)
                    disabled.erase(std::remove(disabled.begin(), disabled.end(), pass.Name), disabled.end());
                else
                    disabled.push_back(pass.Name);
                m_Dirty = true;
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip(inherited ? "Disabled by the parent material." : "Shader pass (tag %s).",
                                  pass.Tag.c_str());
            ImGui::PopID();
        }
        PropertyGrid::EndGroup();
    }

    AssetID MaterialEditorPanel::PublishedMaterial() const
    {
        std::error_code error;
        const auto      file = std::filesystem::weakly_canonical(m_File, error);
        if (error)
            return {};
        for (const auto& choice : m_Choices)
            if (choice.Type == AssetType::Material && choice.SourcePath == file)
                return choice.ID;
        return {};
    }

    void MaterialEditorPanel::DrawUsedBy()
    {
        if (!m_Usage)
            return;
        const AssetID material = PublishedMaterial();
        const auto    uses     = material.IsValid() ? m_Usage(material) : std::vector<MaterialUse> {};
        // A group of free-form content (a list, not rows); the ID part keeps its fold when the count changes.
        const auto title = "Used by (" + std::to_string(uses.size()) + ")###UsedBy";
        if (!PropertyGrid::BeginGroup(title.c_str()))
            return;
        PropertyGrid::BeginFree();
        if (!material.IsValid())
            ImGui::TextDisabled("Not imported yet: save to use it in scenes.");
        else if (uses.empty())
            ImGui::TextDisabled("No mesh in the open scene draws this material.");
        else
            DrawUses(uses);
        PropertyGrid::EndFree();
        PropertyGrid::EndGroup();
    }

    void MaterialEditorPanel::DrawUses(const std::vector<MaterialUse>& uses)
    {
        // Scrolls past a dozen rows: a character can use one material on many parts.
        const float rows = float(std::min<size_t>(uses.size(), 12));
        if (ImGui::BeginChild("##UsedBy", {0, rows * ImGui::GetTextLineHeightWithSpacing() + 4.0f}))
        {
            for (const auto& use : uses)
            {
                ImGui::PushID(int(use.Slot));
                ImGui::PushID(std::to_string(uint64_t(use.Entity)).c_str());
                if (ImGui::Selectable(use.EntityName.c_str()) && m_Select)
                    m_Select(use.Entity);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Select %s", use.EntityName.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled("%s%s", use.SlotName.c_str(), use.Overridden ? "  (assigned here)" : "");
                ImGui::PopID();
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
    }

    std::string MaterialEditorPanel::CurrentText() const { return SerializeMaterialSource(m_Source); }

    void MaterialEditorPanel::DrawPanel(const std::string& panel)
    {
        if (panel == DetailsPanel)
            DrawDetails();
        else if (panel == ParametersPanel)
        {
            if (const auto* schema = Schema())
                DrawParameters(*schema);
            else
                ImGui::TextWrapped("%s", m_SchemaError.c_str());
        }
        else if (panel == PreviewPanel)
            DrawPreview();
        else if (panel == UsedByPanel)
        {
            DrawUsedBy();
            DrawStatus();
        }
    }

    void MaterialEditorPanel::DrawDetails()
    {
        if (m_Service && m_Service->IsReadOnly(m_File))
            ImGui::TextDisabled("Read-only plugin content");
        // Name, parent and Shader, then the render state: grid groups as in the component cards.
        if (PropertyGrid::BeginGroup("Material"))
        {
            DrawIdentity();
            PropertyGrid::EndGroup();
        }
        Schema(); // The render state shows the Shader's passes once it is known.
        const auto* parent = IsInstance() ? ParentEffective() : nullptr;
        const auto id = parent ? parent->Shader : m_Source.Shader;
        if (!IsInstance() || parent)
        {
            if (IsStandardShader(id))
                DrawMaterialShaderDiagnostic("Standard", GetStandardShader());
            else if (m_SchemaShader && m_SchemaShader->assetID == id)
                DrawMaterialShaderDiagnostic(ChoiceName(id), m_SchemaShader->GetData());
        }
        DrawRenderState();
    }

    void MaterialEditorPanel::DrawIdentity()
    {
        char name[256] = {};
        m_Source.Name.copy(name, sizeof(name) - 1);
        if (PropertyGrid::Row("Name") && ImGui::InputText("##name", name, sizeof(name)))
        {
            m_Source.Name = name;
            m_Dirty       = true;
        }

        DrawParent();
        const AssetID     shownShader = IsInstance() && ParentEffective() ? ParentEffective()->Shader : m_Source.Shader;
        const std::string shaderName  = !IsStandardShader(shownShader) ? ChoiceName(shownShader) : "Standard";
        // Disable only for instances: a disabled combo never opens, so the pair cannot
        // straddle the combo's popup window (ImGui asserts on a mismatched stack there).
        if (!PropertyGrid::Row("Shader asset"))
            return;
        if (IsInstance())
            ImGui::BeginDisabled();
        const bool shaderOpen = ImGui::BeginCombo("##shader", shaderName.c_str());
        if (IsInstance())
            ImGui::EndDisabled();
        if (IsInstance() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Inherited from the parent material.");
        if (shaderOpen)
        {
            if (ImGui::Selectable("Standard", IsStandardShader(m_Source.Shader)))
            {
                m_Source.Shader = {};
                m_Dirty         = true;
            }
            if (ImGui::Selectable("Kans3D/SixWaySmoke", m_Source.Shader == SixWaySmokeShaderID()))
            {
                m_Source.Shader = SixWaySmokeShaderID();
                m_Dirty         = true;
            }
            for (const auto& choice : m_Choices)
                if (choice.Type == AssetType::Shader &&
                    AssetChoiceRow(choice, choice.ID == m_Source.Shader))
                {
                    m_Source.Shader = choice.ID;
                    m_Dirty         = true;
                }
            if (shownShader != m_Source.Shader)
                m_PendingTexture.reset();
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Shaders of the project appear here. Add a .shaderprog (surface or vertex + fragment)\n"
                              "that follows the material contract, e.g. assets/shaders/Toon/Toon.shaderprog.");
        if (IsStandardShader(shownShader) && PropertyGrid::Row("Shader variant"))
        {
            uint8_t mask = 0;
            const auto* parent = IsInstance() ? ParentEffective() : nullptr;
            const auto collect = [&](const MaterialSource& source) {
                for (const auto& [key, values] : source.Parameters)
                {
                    if (&source == parent && m_Source.Parameters.count(key))
                        continue;
                    float value[4] {};
                    for (size_t i = 0; i < values.size() && i < 4; ++i)
                        value[i] = static_cast<float>(values[i]);
                    mask |= StandardParameterFeature(key, value);
                }
            };
            if (parent) collect(*parent);
            collect(m_Source);
            std::string label = "Base";
            if (mask & StandardCoat) label += ", Clear coat";
            if (mask & StandardSheen) label += ", Sheen";
            if (mask & StandardTransmission) label += ", Transmission";
            if (mask & StandardDetail) label += ", Detail";
            ImGui::TextWrapped("%s", label.c_str());
        }
    }

    void MaterialEditorPanel::DrawStatus()
    {
        if (m_Status.empty())
            return;
        ImGui::Separator();
        ImGui::TextWrapped("%s", m_Status.c_str());
    }

    void MaterialEditorPanel::Update()
    {
        FinishPendingTexture();
        TrackEdits();
        if (m_Building && m_Service)
        {
            auto snapshot = m_Service->GetSnapshot();
            if (const auto* status = std::get_if<EditorAssetImportSnapshot>(&snapshot);
                status && status->State != EditorAssetImportState::Building)
            {
                m_Building = false;
                if (status->State == EditorAssetImportState::Succeeded)
                    m_Status = "Saved and imported.";
                else
                    m_Status = status->Error ? status->Error->Message : std::string("Import did not finish.");
            }
        }
    }
} // namespace Kans
