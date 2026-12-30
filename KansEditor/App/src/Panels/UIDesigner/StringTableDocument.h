#pragma once
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/UI/StringTable.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "KansEditorCore/Assets/EditorAssetChoice.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/Windows/AssetEditorWindow.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    class StringTableDocument final : public AssetEditorDocument
    {
        friend class EditorLayer;
        std::filesystem::path m_File;
        StringTable           m_Data;
        AssetDocument         m_SourceFile;
        std::string           m_Key, m_Query, m_NewKey, m_NewLocale, m_Status;
        bool                     m_FilterDirty = true;
        std::vector<std::string> m_Keys;
        std::string              m_Rename;
        bool                  m_Loaded = false;
        AssetID               m_ID;
        void                  Publish()
        {
            if (m_ID.IsValid())
                PublishStringTableEdit(m_ID, IsDirty() ? CreateRef<StringTableAsset>(m_Data) : nullptr);
        }
        struct Change
        {
            std::string                        Key, Locale;
            std::optional<std::string>         Before, After;
            std::map<std::string, std::string> Column;
            std::shared_ptr<const StringTable> Previous, Replacement;
        };
        std::vector<Change>   m_History;
        size_t                m_Index = 0;
        std::optional<size_t> m_Saved = 0;
        ImGuiID               m_Edit  = 0;

        void Apply(const Change& change, bool forward)
        {
            m_FilterDirty     = true;
            if (change.Replacement)
            {
                m_Data = forward ? *change.Replacement : *change.Previous;
                if (!m_Data.Entries.count(m_Key))
                    m_Key = m_Data.Entries.empty() ? "" : m_Data.Entries.begin()->first;
                return;
            }
            const auto& value = forward ? change.After : change.Before;
            if (!change.Key.empty() && change.Locale.empty())
            {
                const auto& previous = forward ? change.Before : change.After;
                if (previous)
                    m_Data.Entries.erase(*previous);
                if (value)
                    m_Data.Entries[*value] = change.Column;
                m_Key = value.value_or(m_Data.Entries.empty() ? "" : m_Data.Entries.begin()->first);
                return;
            }
            if (change.Key.empty())
            {
                if (change.Locale.empty())
                    m_Data.DefaultLocale = *value;
                else if (value)
                {
                    m_Data.Locales.insert(m_Data.Locales.begin() + std::stoul(*value), change.Locale);
                    for (const auto& [key, text] : change.Column)
                        m_Data.Entries.at(key)[change.Locale] = text;
                }
                else
                {
                    m_Data.Locales.erase(std::find(m_Data.Locales.begin(), m_Data.Locales.end(), change.Locale));
                    for (const auto& [key, text] : change.Column)
                        m_Data.Entries.at(key).erase(change.Locale);
                }
            }
            else
            {
                auto& row = m_Data.Entries[change.Key];
                if (value)
                    row[change.Locale] = *value;
                else
                    row.erase(change.Locale);
                if (row.empty())
                    m_Data.Entries.erase(change.Key);
                m_Key = change.Key;
            }
        }
        void Record(Change change, ImGuiID edit = 0)
        {
            if (m_Saved && *m_Saved > m_Index)
                m_Saved.reset();
            m_History.resize(m_Index);
            Apply(change, true);
            if (edit && edit == m_Edit && m_Index && m_History.back().Key == change.Key &&
                m_History.back().Locale == change.Locale)
                m_History.back().After = change.After;
            else
            {
                m_History.push_back(std::move(change));
                ++m_Index;
            }
            m_Edit = edit;
            Publish();
        }

    public:
        std::string ToolSnapshot() const
        {
            if (m_Edit && ImGui::GetCurrentContext() && ImGui::GetActiveID() == m_Edit)
                throw std::invalid_argument("Finish editing the translation first");
            auto text = SerializeStringTable(m_Data);
            if (auto* error = std::get_if<AssetError>(&text))
                throw std::invalid_argument(error->Message);
            return std::get<std::string>(text);
        }
        void ApplyToolSnapshot(const std::string& text, bool saved)
        {
            if (text != ToolSnapshot())
            {
                auto table = ParseStringTable(reinterpret_cast<const std::byte*>(text.data()), text.size());
                if (auto* error = std::get_if<AssetError>(&table))
                    throw std::invalid_argument(error->Message);
                Change change;
                change.Previous    = std::make_shared<StringTable>(m_Data);
                change.Replacement = std::make_shared<StringTable>(std::get<StringTable>(std::move(table)));
                Record(std::move(change));
            }
            if (saved)
                m_Saved = m_Index;
            Publish();
        }
        EditorAssetImportService* Service = nullptr;
        explicit StringTableDocument(std::filesystem::path path) : m_File(std::move(path)) {}
        void BindID(const std::vector<EditorAssetChoice>& choices)
        {
            for (const auto& choice : choices)
                if (choice.Type == AssetType::StringTable && SameEditorSource(choice.SourcePath, m_File))
                {
                    if (m_ID != choice.ID)
                    {
                        PublishStringTableEdit(m_ID, {});
                        m_ID = choice.ID;
                        Publish();
                    }
                    return;
                }
        }
        void Closed() override
        {
            PublishStringTableEdit(m_ID, {});
            if (OnToolClose)
                OnToolClose();
        }
        std::function<void()>        OnToolClose;
        const std::filesystem::path& GetFile() const override { return m_File; }
        void                         SetFile(const std::filesystem::path& file) override { m_File = file; }
        AutosaveSource CaptureAutosave() override
        {
            return {m_File, "String table", [data = m_Data] {
                auto encoded = SerializeStringTable(data);
                if (auto* error = std::get_if<AssetError>(&encoded))
                    throw std::runtime_error(error->Message);
                return std::get<std::string>(std::move(encoded));
            }};
        }
        bool                         IsDirty() const override { return m_Saved != m_Index; }
        bool                         CanUndo() const override { return m_Index > 0; }
        bool                         CanRedo() const override { return m_Index < m_History.size(); }
        void                         Undo() override
        {
            if (CanUndo())
            {
                m_Edit = 0;
                Apply(m_History[--m_Index], false);
                Publish();
            }
        }
        void Redo() override
        {
            if (CanRedo())
            {
                m_Edit = 0;
                Apply(m_History[m_Index++], true);
                Publish();
            }
        }
        void Revert() override
        {
            auto bytes = ReadProductFile(m_File, 16 * 1024 * 1024);
            if (auto error = std::get_if<AssetError>(&bytes))
            {
                m_Status = error->Message;
                return;
            }
            auto& buffer = std::get<std::vector<std::byte>>(bytes);
            auto  parsed = ParseStringTable(buffer.data(), buffer.size());
            if (auto error = std::get_if<AssetError>(&parsed))
            {
                m_Status = error->Message;
                return;
            }
            m_SourceFile.Disk.assign(reinterpret_cast<const char*>(buffer.data()), buffer.size());
            m_Data   = std::get<StringTable>(std::move(parsed));
            m_FilterDirty = true;
            m_Loaded = true;
            m_Index  = 0;
            m_Saved  = 0;
            m_History.clear();
            m_Status.clear();
            Publish();
            m_Key = m_Data.Entries.empty() ? "" : m_Data.Entries.begin()->first;
        }
        bool Save() override
        {
            if (!m_Loaded || !IsDirty())
                return m_Loaded;
            if (Service && Service->IsReadOnly(m_File))
            {
                m_Status = "Plugin content is read-only.";
                return false;
            }
            auto encoded = SerializeStringTable(m_Data);
            if (auto error = std::get_if<AssetError>(&encoded))
            {
                m_Status = error->Message;
                return false;
            }
            if (auto error = m_SourceFile.WriteSource(m_File, std::get<std::string>(encoded)))
            {
                m_Status = error->Message;
                return false;
            }
            m_SourceFile.Disk = std::get<std::string>(std::move(encoded));
            m_Saved  = m_Index;
            m_Edit   = 0;
            m_Status = BuildSavedSource(Service, m_File);
            if (!Service)
                Publish();
            return true;
        }
        bool RenameKey(const std::string& key, const std::string& name)
        {
            if (!m_Data.Entries.count(key) || !ValidStringKey(name) || m_Data.Entries.count(name))
                return false;
            Record({key, {}, key, name, m_Data.Entries.at(key)});
            return true;
        }
        bool DeleteKey(const std::string& key)
        {
            if (!m_Data.Entries.count(key))
                return false;
            Record({key, {}, key, {}, m_Data.Entries.at(key)});
            return true;
        }
        void SetTranslation(const std::string& key, const std::string& tag, std::string value, ImGuiID edit = 0)
        {
            auto& row = m_Data.Entries[key];
            Record(
                {key, tag, row.count(tag) ? std::optional<std::string>(row.at(tag)) : std::nullopt, std::move(value)},
                edit);
        }
        void Update() override
        {
            if (ImGui::GetActiveID() != m_Edit)
                m_Edit = 0;
        }
        void DrawPanel(const std::string& panel) override
        {
            if (panel == "StringTable.Keys")
            {
                auto previous = m_Status;
                UpdateSavedStatus(Service, m_File, m_Status);
                if (previous != m_Status && !IsDirty())
                    Publish();
                if (!m_Status.empty())
                    ImGui::TextWrapped("%s", m_Status.c_str());
                if (!m_Loaded)
                    return;
                m_FilterDirty |= ImGui::InputTextWithHint("##search", "Search keys", &m_Query);
                ImGui::InputTextWithHint("##key", "New key", &m_NewKey);
                ImGui::SameLine();
                ImGui::BeginDisabled(!ValidStringKey(m_NewKey) || m_Data.Entries.count(m_NewKey) ||
                                     m_Data.Entries.size() >= 100000);
                if (ImGui::Button("Add"))
                {
                    SetTranslation(m_NewKey, m_Data.DefaultLocale, "");
                    m_NewKey.clear();
                    m_Query.clear();
                }
                ImGui::EndDisabled();
                if (m_FilterDirty)
                {
                    m_Keys.clear();
                    for (const auto& [key, row] : m_Data.Entries)
                        if (key.find(m_Query) != std::string::npos)
                            m_Keys.push_back(key);
                    m_FilterDirty = false;
                }
                bool shortcuts = ImGui::IsWindowFocused() && !ImGui::IsAnyItemActive() && m_Data.Entries.count(m_Key);
                bool rename    = shortcuts && ImGui::IsKeyPressed(ImGuiKey_F2, false);
                bool erase     = shortcuts && ImGui::IsKeyPressed(ImGuiKey_Delete, false);
                ImGuiListClipper clip;
                clip.Begin(int(m_Keys.size()));
                while (clip.Step())
                    for (int j = clip.DisplayStart; j < clip.DisplayEnd; ++j)
                    {
                        const auto& key = m_Keys[j];
                        const auto& row = m_Data.Entries.at(key);
                        ImGui::PushID(j);
                        if (ImGui::Selectable((key + (row.size() < m_Data.Locales.size() ? "  (missing)" : "")).c_str(),
                                              key == m_Key))
                            m_Key = key;
                        if (ImGui::BeginPopupContextItem("Key actions"))
                        {
                            m_Key = key;
                            rename |= ImGui::MenuItem("Rename", "F2");
                            erase |= ImGui::MenuItem("Delete", "Delete");
                            ImGui::EndPopup();
                        }
                        ImGui::PopID();
                    }
                if (erase)
                    DeleteKey(m_Key);
                else if (rename)
                {
                    m_Rename = m_Key;
                    ImGui::OpenPopup("Rename key");
                }
                if (ImGui::BeginPopupModal("Rename key", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
                {
                    ImGui::TextUnformatted("UI files stay unchanged. Labels with the old key show their own text.");
                    ImGui::InputText("New name", &m_Rename);
                    ImGui::BeginDisabled(!ValidStringKey(m_Rename) || m_Data.Entries.count(m_Rename));
                    if (ImGui::Button("Rename") && RenameKey(m_Key, m_Rename))
                        ImGui::CloseCurrentPopup();
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    if (ImGui::Button("Cancel"))
                        ImGui::CloseCurrentPopup();
                    ImGui::EndPopup();
                }
                return;
            }
            if (!m_Loaded || !PropertyGrid::BeginGroup("Languages"))
                return;
            if (PropertyGrid::Row("Default") && ImGui::BeginCombo("##default", m_Data.DefaultLocale.c_str()))
            {
                for (const auto& tag : m_Data.Locales)
                {
                    const bool complete = std::all_of(m_Data.Entries.begin(),
                                                      m_Data.Entries.end(),
                                                      [&](const auto& row) { return row.second.count(tag); });
                    ImGui::BeginDisabled(!complete);
                    if (ImGui::Selectable(tag.c_str(), tag == m_Data.DefaultLocale) && tag != m_Data.DefaultLocale)
                        Record({{}, {}, m_Data.DefaultLocale, tag});
                    ImGui::EndDisabled();
                }
                ImGui::EndCombo();
            }
            if (PropertyGrid::Row("Add language"))
            {
                ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .65f);
                ImGui::InputTextWithHint("##language", "ja", &m_NewLocale);
                ImGui::SameLine();
                auto tag = CanonicalLocale(m_NewLocale);
                ImGui::BeginDisabled(tag.empty() || m_Data.Locales.size() >= 64 ||
                                     std::find(m_Data.Locales.begin(), m_Data.Locales.end(), tag) !=
                                         m_Data.Locales.end());
                if (ImGui::Button("Add"))
                {
                    Record({{}, tag, {}, std::to_string(m_Data.Locales.size())});
                    m_NewLocale.clear();
                }
                ImGui::EndDisabled();
            }
            for (size_t i = 0; i < m_Data.Locales.size(); ++i)
            {
                auto tag = m_Data.Locales[i];
                ImGui::PushID(tag.c_str());
                bool remove = false;
                if (PropertyGrid::Row(tag.c_str()))
                {
                    ImGui::BeginGroup();
                    if (m_Data.Entries.count(m_Key))
                    {
                        auto&       row     = m_Data.Entries.at(m_Key);
                        bool        missing = !row.count(tag);
                        std::string value   = missing ? "" : row.at(tag);
                        if (missing)
                            ImGui::TextDisabled("Missing translation");
                        if (ImGui::InputTextMultiline(
                                "##value", &value, {-FLT_MIN, ImGui::GetTextLineHeightWithSpacing() * 5}))
                            SetTranslation(m_Key, tag, value, ImGui::GetActiveID());
                        if (missing && ImGui::SmallButton("Use empty text"))
                            SetTranslation(m_Key, tag, "");
                    }
                    if (tag != m_Data.DefaultLocale)
                        remove = ImGui::SmallButton("Remove language");
                    ImGui::EndGroup();
                }
                ImGui::PopID();
                if (remove)
                {
                    Change change {{}, tag, std::to_string(i), {}};
                    for (const auto& [key, row] : m_Data.Entries)
                        if (row.count(tag))
                            change.Column[key] = row.at(tag);
                    Record(std::move(change));
                    break;
                }
            }
            PropertyGrid::EndGroup();
        }
    };
} // namespace Kans
