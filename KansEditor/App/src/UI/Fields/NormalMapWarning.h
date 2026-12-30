#pragma once
#include "PropertyGrid.h"
#include "UI/Widgets/EditorIcons.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"

namespace Kans::Widgets
{
    inline std::string ImportNormalMap(EditorAssetImportService& imports, SourceAssetID id)
    {
        auto schema = imports.GetSettingsSchema(id);
        if (auto* error = std::get_if<AssetError>(&schema))
            return error->Message;
        if (!std::get<ImportSettingsSchema>(schema).Find("usage"))
            return "Extract the embedded texture before changing its usage.";
        auto sources = imports.GetSources();
        if (auto* error = std::get_if<AssetError>(&sources))
            return error->Message;
        for (const auto& source : std::get<std::vector<SourceAssetMetadata>>(sources))
        {
            if (source.sourceAssetID != id)
                continue;
            auto config = source.Import;
            auto& settings = config.Settings;
            settings["usage"] = "normal";
            settings["color_space"] = "linear";
            if (settings.count("alpha_mode") && settings.at("alpha_mode") == "premultiplied")
                settings["alpha_mode"] = "auto";
            auto saved = imports.SetSourceImportConfiguration(id, config);
            if (auto* error = std::get_if<AssetError>(&saved))
                return error->Message;
            AssetBuildOptions options;
            options.Target = EditorAssetTarget;
            auto started = imports.Start(id, options);
            if (auto* error = std::get_if<AssetError>(&started))
                return error->Message;
            return {};
        }
        return "Texture source is missing.";
    }

    inline void NormalMapWarning(AssetManager* assets, EditorAssetImportService* imports, AssetID texture)
    {
        if (!assets || !imports || !texture.IsValid())
            return;
        const auto status = assets->Request<TextureAsset>(texture);
        if (!status.IsReady() || status.Asset->GetData().Usage == TextureUsage::Normal)
            return;
        ImGui::PushID(texture.ToString().c_str());
        PropertyGrid::Begin("##normalUsage");
        if (PropertyGrid::Row(ICON_FA_TRIANGLE_EXCLAMATION " Not a normal map",
                              "This texture is not marked as a normal map. Reimport it with linear normal data."))
        {
            if (ImGui::Button("Fix now"))
            {
                auto error = ImportNormalMap(*imports, texture.GetSourceID());
                if (!error.empty())
                    CORE_ERROR("Cannot reimport normal map {}: {}", texture.ToString(), error);
            }
        }
        PropertyGrid::End();
        ImGui::PopID();
    }
}
