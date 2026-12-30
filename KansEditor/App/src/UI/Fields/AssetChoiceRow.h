#pragma once
#include <imgui.h>
#include "Kans3D/ImGui/EditorTheme.h"
#include "KansEditorCore/Assets/AssetChoiceImport.h"
#include "UI/Fields/Picker.h"

namespace Kans
{
    // One row of an asset picker. A file that was never imported is dimmed and imported when it is chosen.
    inline bool AssetChoiceRow(const EditorAssetChoice& choice,
                               const std::string&       name,
                               bool                     selected,
                               ImGuiSelectableFlags     flags = 0)
    {
        if (choice.Imported)
            return Picker::Row(name.c_str(), selected, flags);
        const auto& imports = AssetChoiceImport::Get();
        ImGui::PushID(choice.Name.c_str());
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().TextDim);
        // The label changes while it is imported; the ID does not.
        const bool chosen = Picker::Row((imports.Label(choice, name) + "###choice").c_str(), selected, flags);
        ImGui::PopStyleColor();
        ImGui::PopID();
        if (chosen)
            imports.Use(choice);
        return chosen;
    }
    inline bool AssetChoiceRow(const EditorAssetChoice& choice, bool selected, ImGuiSelectableFlags flags = 0)
    {
        return AssetChoiceRow(choice, choice.Name, selected, flags);
    }

    // Files that hold assets of the type but were never imported: choosing one imports it and its contents
    // take its place in the open list. Returns the chosen one.
    template<class Matches>
    const EditorAssetChoice* AssetFileRows(AssetType type, const Matches& matches)
    {
        const EditorAssetChoice* chosen = nullptr;
        if (AssetChoiceImport::FileHolds(type))
            for (const auto& file : AssetChoiceImport::Get().Files)
                if (matches(file.Name) && AssetChoiceRow(file, false, ImGuiSelectableFlags_DontClosePopups))
                    chosen = &file;
        return chosen;
    }
} // namespace Kans
