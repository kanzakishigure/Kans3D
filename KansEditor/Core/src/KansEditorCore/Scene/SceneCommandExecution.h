#pragma once
#include "ScenePrefabCommands.h"

namespace Kans
{
    namespace SceneCommand
    {
        J Execute(Scene&                                    scene,
                  const std::string&                        op,
                  const J&                                  a,
                  Journal*                                  journal   = nullptr,
                  std::vector<UUID>*                        touched   = nullptr,
                  const std::map<std::string, std::string>* aliases   = nullptr,
                  const std::function<J()>&                 assetRows = {},
                  const AssetDocuments*                     documents = nullptr,
                  PrefabWrites*                             writes = nullptr);
    } // namespace SceneCommand
} // namespace Kans
