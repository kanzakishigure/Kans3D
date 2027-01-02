#pragma once
#include "SceneCommandArguments.h"
#include "KansEditorCore/Audio/OfflineLevels.h"

namespace Kans
{
    namespace SceneCommand
    {
        void MixStep(ScenePlaySession&   play,
                     Scene&              scene,
                     double              previous = 0,
                     std::vector<float>* output   = nullptr,
                     OfflineLevels*      levels   = nullptr);
        J MixRange(ScenePlaySession& play, Scene& scene, const fs::path& root, const J& args);
        J MatchAssets(const J& products, const std::string& name, const J& args);
        J ApplyAt(const fs::path&              root,
                  Scene&                       scene,
                  SceneHistory&                history,
                  const std::string&           name,
                  const J&                     inputArgs,
                  OperationAccess              level,
                  bool                         editorReply = false,
                  const std::function<J()>&    assetRows   = {},
                  const std::function<void()>& publish     = {},
                  const AssetDocuments*        documents   = nullptr,
                  const std::string&           undoLabel   = {});
    } // namespace SceneCommand
} // namespace Kans
