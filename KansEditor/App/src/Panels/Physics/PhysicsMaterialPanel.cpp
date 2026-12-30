#include "PhysicsMaterialPanel.h"
#include <imgui.h>
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Physics/Scene/PhysicsEquality.h"
#include "Components/ComponentEditors.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "KansEditorCore/Physics/PhysicsEditing.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    bool PhysicsMaterialPanel::Open(const std::filesystem::path& file, bool discard)
    {
        if (!discard && SameEditorSource(m_File, file))
            return true;
        if (!discard && IsDirty() && !Save())
            return false;
        auto loaded = PhysicsEditing::LoadPhysicsMaterialFile(file);
        if (const auto* error = std::get_if<AssetError>(&loaded))
        {
            m_Status = error->Message;
            return false;
        }
        if (discard && m_Sources && SameEditorSource(m_File, file))
            if (auto* draft = m_Sources->WorkingCopy(file, false))
                draft->Reset({}, {});
        m_File   = file;
        m_Values = m_Saved = std::get<PhysicsMaterialValues>(loaded);
        m_Dirty            = false;
        m_Status.clear();
        return true;
    }

    bool PhysicsMaterialPanel::Save()
    {
        if (m_File.empty() || (m_Service && m_Service->IsReadOnly(m_File)))
        {
            m_Status = m_File.empty() ? "Open a physics material first." : "Plugin content is read-only.";
            return false;
        }
        if (auto error = PhysicsEditing::SavePhysicsMaterialFile(m_File, m_Values, m_Sources))
        {
            m_Status = error->Message;
            return false;
        }
        m_Saved  = m_Values;
        m_Dirty  = false;
        m_Status = BuildSavedSource(m_Service, m_File);
        return true;
    }

    void PhysicsMaterialPanel::Draw()
    {
        m_Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        if (m_File.empty())
        {
            ImGui::TextDisabled("%s",
                                m_Status.empty() ? "Open a .physmat file from the Content Browser." : m_Status.c_str());
            return;
        }
        ImGui::TextUnformatted(ICON_FA_ATOM);
        ImGui::SameLine();
        ImGui::TextUnformatted((m_File.filename().u8string() + (m_Dirty ? "  *" : "")).c_str());
        ImGui::BeginDisabled(!m_Dirty);
        if (ImGui::Button(ICON_FA_FLOPPY_DISK "  Save"))
            Save();
        ImGui::SameLine();
        if (ImGui::Button(ICON_FA_ROTATE_LEFT "  Revert"))
            Open(m_File, true);
        ImGui::EndDisabled();
        UpdateSavedStatus(m_Service, m_File, m_Status);
        if (!m_Status.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", m_Status.c_str());
        }
        if (PropertyGrid::BeginGroup("Surface"))
        {
            if (ComponentEditors::PhysicsMaterialRows(m_Values))
                m_Dirty = !(m_Values == m_Saved);
            PropertyGrid::EndGroup();
        }
        ImGui::TextDisabled("Combine: how two touching surfaces' values mix (the higher mode of the pair wins).");
        // How the surface treats sound: audio occlusion transmits through it by these bands.
        if (PropertyGrid::BeginGroup("Acoustics"))
        {
            if (ComponentEditors::AcousticMaterialRows(m_Values.Acoustics, &m_Acoustic))
                m_Dirty = !(m_Values == m_Saved);
            PropertyGrid::EndGroup();
        }
        if (m_Dirty && m_Focused && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
            Save();
    }
} // namespace Kans
