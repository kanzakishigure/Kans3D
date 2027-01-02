#include "MaterialParameterCollectionPanel.h"
#include <algorithm>
#include <fstream>
#include <sstream>
#include "Kans3D/ImGui/EditorTheme.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Panels/ContentBrowser/BrowserModel.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    void MaterialParameterCollectionPanel::Bind(EditorAssetImportService* service)
    {
        if (m_Service != service)
        {
            m_File.clear();
            m_Documents.clear();
            m_Status.clear();
            m_Dirty = m_Focused = false;
            m_Service           = service;
        }
    }

    bool MaterialParameterCollectionPanel::Open(const std::filesystem::path& file, bool discard)
    {
        if (!discard && SameEditorSource(m_File, file))
            return true;
        if (!discard && IsDirty() && !Save())
            return false;
        const auto existing = m_Documents.find(file);
        // Discard applies to the previous file. Only Revert reloads the current draft.
        if (existing != m_Documents.end() && existing->second.Dirty() && !(discard && SameEditorSource(m_File, file)))
        {
            m_File = file;
            RefreshPanel(file);
            return true;
        }
        std::ifstream input(file, std::ios::binary);
        if (!input)
        {
            m_Status = "Cannot open collection";
            return false;
        }
        std::ostringstream text;
        text << input.rdbuf();
        auto parsed = ParseMaterialParameterCollection(text.str());
        if (const auto* error = std::get_if<AssetError>(&parsed))
        {
            m_Status = error->Message;
            return false;
        }
        m_File    = file;
        m_Data    = std::get<MaterialParameterCollection>(std::move(parsed));
        auto& doc = m_Documents[file];
        if (discard || doc.Current.empty() || doc.Disk != text.str())
            doc.Reset(text.str(), std::get<std::string>(SerializeMaterialParameterCollection(m_Data)) + '\n');
        m_Dirty = false;
        m_Status.clear();
        return true;
    }

    AssetDocument* MaterialParameterCollectionPanel::ToolDocument(const std::filesystem::path& file, bool editing)
    {
        const auto it = m_Documents.find(file);
        if (it == m_Documents.end())
            return editing ? &m_Documents[file] : nullptr;
        if (SameEditorSource(m_File, file) && m_Dirty)
        {
            auto encoded = SerializeMaterialParameterCollection(m_Data);
            if (!std::holds_alternative<std::string>(encoded) ||
                std::get<std::string>(encoded) + '\n' != it->second.Current)
                throw std::runtime_error("Finish editing the collection first");
        }
        return &it->second;
    }

    void MaterialParameterCollectionPanel::RefreshPanel(const std::filesystem::path& file)
    {
        if (!SameEditorSource(m_File, file))
            return;
        const auto& doc = m_Documents.at(file);
        m_Data          = std::get<MaterialParameterCollection>(ParseMaterialParameterCollection(doc.Current));
        m_Dirty         = doc.Dirty();
        m_Status.clear();
    }

    void MaterialParameterCollectionPanel::FileMoved(const std::filesystem::path& from, const std::filesystem::path& to)
    {
        if (auto file = Browser::FollowMove(m_File, from, to))
            m_File = *file;
        std::map<std::filesystem::path, AssetDocument> moved;
        for (auto& [path, doc] : m_Documents)
            moved.emplace(Browser::FollowMove(path, from, to).value_or(path), std::move(doc));
        m_Documents = std::move(moved);
    }

    std::vector<std::filesystem::path> MaterialParameterCollectionPanel::UnsavedDrafts() const
    {
        std::vector<std::filesystem::path> result;
        for (const auto& [file, doc] : m_Documents)
            if (doc.Dirty() && !SameEditorSource(m_File, file))
                result.push_back(file);
        return result;
    }

    bool MaterialParameterCollectionPanel::Save()
    {
        if (m_File.empty() || (m_Service && m_Service->IsReadOnly(m_File)))
        {
            m_Status = m_File.empty() ? "Open a collection first." : "Plugin content is read-only.";
            return false;
        }
        auto encoded = SerializeMaterialParameterCollection(m_Data);
        if (const auto* error = std::get_if<AssetError>(&encoded))
        {
            m_Status = error->Message;
            return false;
        }
        auto& doc = m_Documents.at(m_File);
        if (auto error =
                m_Dirty ? doc.Save(m_File, std::get<std::string>(encoded) + '\n') : doc.WriteSource(m_File, doc.Disk))
        {
            m_Status = error->Message;
            return false;
        }
        if (!m_Dirty)
            return true;
        m_Dirty  = false;
        m_Status = BuildSavedSource(m_Service, m_File);
        return true;
    }

    void MaterialParameterCollectionPanel::Draw()
    {
        m_Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        UpdateSavedStatus(m_Service, m_File, m_Status);
        if (!m_Status.empty())
            ImGui::TextColored(EditorTheme::Colors().TextDim, "%s", m_Status.c_str());
        if (m_File.empty())
            return;
        const bool readOnly = m_Service && m_Service->IsReadOnly(m_File);
        ImGui::TextUnformatted((m_File.filename().u8string() + (m_Dirty ? " *" : "")).c_str());
        ImGui::BeginDisabled(readOnly);
        ImGui::BeginDisabled(!m_Dirty);
        if (ImGui::Button("Save"))
            Save();
        ImGui::SameLine();
        if (ImGui::Button("Revert"))
            Open(m_File, true);
        ImGui::EndDisabled();
        auto& doc = m_Documents.at(m_File);
        for (bool redo : {false, true})
        {
            ImGui::SameLine();
            ImGui::BeginDisabled((redo ? doc.Redo : doc.Undo).empty());
            if (ImGui::Button(redo ? "Redo" : "Undo"))
            {
                doc.Step(redo);
                doc.UserEdited = doc.Dirty();
                RefreshPanel(m_File);
            }
            ImGui::EndDisabled();
        }
        if (PropertyGrid::BeginCard("Collection", ICON_FA_SLIDERS, "Collection"))
        {
            if (PropertyGrid::BeginGroup("Settings"))
            {
                m_Dirty |= PropertyGrid::InputText("Name", m_Data.Name);
                PropertyGrid::EndGroup();
            }
            ImGui::BeginDisabled(m_Data.Parameters.size() >= MaterialParameterLimit);
            if (ImGui::Button("Add parameter"))
            {
                std::string name = "Parameter";
                for (unsigned i = 1; std::any_of(m_Data.Parameters.begin(),
                                                 m_Data.Parameters.end(),
                                                 [&](const auto& p) { return p.Name == name; });
                     ++i)
                    name = "Parameter" + std::to_string(i);
                m_Data.Parameters.push_back({std::move(name)});
                m_Dirty = true;
            }
            ImGui::EndDisabled();
            size_t removed = m_Data.Parameters.size();
            for (size_t i = 0; i < m_Data.Parameters.size(); ++i)
            {
                ImGui::PushID(int(i));
                auto& p = m_Data.Parameters[i];
                if (PropertyGrid::BeginGroup((p.Name + "###parameter").c_str()))
                {
                    m_Dirty |= PropertyGrid::InputText("Name", p.Name);
                    const char* types[] = {"Scalar", "Vec4"};
                    int         type    = int(p.Type);
                    if (PropertyGrid::Combo("Type", types, 2, type))
                    {
                        SetVectorParameter(p, type == 1);
                        m_Dirty = true;
                    }
                    if (p.Type == MaterialParameterType::Scalar)
                        m_Dirty |= PropertyGrid::Float("Default", p.Default.x);
                    else if (PropertyGrid::Row("Default"))
                        m_Dirty |= ImGui::DragFloat4("##default", &p.Default.x, 0.1f);
                    bool range = p.Range.has_value();
                    if (PropertyGrid::Checkbox("Range hint", range))
                    {
                        p.Range = range ? std::optional<glm::vec2>(glm::vec2(0, 1)) : std::nullopt;
                        m_Dirty = true;
                    }
                    if (p.Range)
                    {
                        m_Dirty |= PropertyGrid::Float("Minimum", p.Range->x);
                        m_Dirty |= PropertyGrid::Float("Maximum", p.Range->y);
                    }
                    if (PropertyGrid::Row("Parameter") && ImGui::SmallButton("Remove"))
                        removed = i;
                    PropertyGrid::EndGroup();
                }
                ImGui::PopID();
            }
            if (removed < m_Data.Parameters.size())
            {
                m_Data.Parameters.erase(m_Data.Parameters.begin() + removed);
                m_Dirty = true;
            }
        }
        PropertyGrid::EndCard();
        ImGui::EndDisabled();
        if (m_Dirty && !ImGui::IsAnyItemActive())
        {
            auto encoded = SerializeMaterialParameterCollection(m_Data);
            if (const auto* text = std::get_if<std::string>(&encoded))
            {
                if (*text + '\n' != doc.Current)
                {
                    doc.Commit(*text + '\n');
                    doc.UserEdited = doc.Dirty();
                }
                m_Dirty = doc.Dirty();
            }
        }
        if (!readOnly && m_Focused && m_Dirty && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
            Save();
    }
} // namespace Kans
