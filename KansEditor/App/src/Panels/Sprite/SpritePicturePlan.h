#pragma once
#include <imgui.h>
#include "Kans3D/Asset/Importer/ImporterRegistry.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Assets/SpriteSequences.h"

namespace Kans
{
    // Until the importer assigns stable sprite IDs the preview contains counts only.
    class SpritePicturePlan
    {
        using Path  = std::filesystem::path;
        using Batch = EditorAssetImportService::PictureBatch;
        std::vector<Batch> m_Batches;
        bool               m_Building = false;
        std::string        m_Error;

    public:
        std::vector<SpriteSequence> Sequences;
        void                        Scan(EditorAssetImportService& service,
                                         const Path&               folder,
                                         const std::set<Path>&     files   = {},
                                         const SpriteAnimation*    current = nullptr)
        {
            if (m_Building)
                return;
            m_Batches.clear();
            Sequences.clear();
            m_Error.clear();
            try
            {
                Sequences = PlanSpritePictures(service, folder, files, current, m_Batches);
            }
            catch (const std::exception& e)
            {
                m_Error = e.what();
                m_Batches.clear();
            }
        }
        bool Draw(EditorAssetImportService& service, const std::function<void()>& rescan)
        {
            if (!m_Error.empty())
            {
                ImGui::TextWrapped("%s", m_Error.c_str());
                if (ImGui::Button("Check again"))
                    rescan();
                return false;
            }
            if (m_Building)
            {
                auto job = service.GetSnapshot();
                if (auto error = std::get_if<AssetError>(&job))
                {
                    m_Error    = error->Message;
                    m_Building = false;
                    return false;
                }
                auto& snapshot = std::get<EditorAssetImportSnapshot>(job);
                if (snapshot.State == EditorAssetImportState::Building)
                {
                    ImGui::TextUnformatted("Preparing pictures...");
                    return false;
                }
                m_Building = false;
                if (snapshot.Error || snapshot.SessionError || snapshot.State == EditorAssetImportState::Cancelled)
                {
                    m_Error = snapshot.Error        ? snapshot.Error->Message :
                              snapshot.SessionError ? snapshot.SessionError->Message :
                                                      "Picture import cancelled";
                    return false;
                }
                if (m_Batches.empty())
                {
                    rescan();
                    return false;
                }
            }
            else
            {
                if (m_Batches.empty())
                    return true;
                size_t count = 0;
                for (auto& batch : m_Batches)
                    count += batch.Sources.size();
                ImGui::TextWrapped("Import %zu pictures as sprites first.", count);
                if (!ImGui::Button("Prepare sprites"))
                    return false;
            }
            auto result = service.StartPictures(m_Batches.back());
            if (auto error = std::get_if<AssetError>(&result))
                m_Error = error->Message;
            else
            {
                m_Batches.pop_back();
                m_Building = true;
            }
            return false;
        }
    };
} // namespace Kans