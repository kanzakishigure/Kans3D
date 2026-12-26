#pragma once
#include <string>
#include <tuple>
#include <vector>
#include "Kans3D/Core/UUID.h"

namespace Kans
{
    struct TakeSource
    {
        UUID                     Target    = 0;
        bool                     Transform = true, Active = false;
        std::vector<std::string> Properties;
        std::string              CustomPath;
        bool                     Enabled = true;
        bool                     operator==(const TakeSource& other) const
        {
            return std::tie(Target, Transform, Active, Properties, CustomPath, Enabled) ==
                   std::tie(
                       other.Target, other.Transform, other.Active, other.Properties, other.CustomPath, other.Enabled);
        }
    };

    struct TakeOptions
    {
        float Countdown = 0, Position = .001f, Degrees = .1f, Percent = .1f;
        float TeleportDistance = 2;
        bool  IncludeSpawned   = true;
        bool  SpawnTransform = true, SpawnActive = true;
    };

    struct TakeSettings
    {
        TakeOptions             Options;
        std::vector<TakeSource> Sources;
        bool                    StartPlay = true, RuntimeSpawns = false;
        int                     Rate = 30;
        std::string             Name;
        TakeSettings() { Options.IncludeSpawned = false; }
        auto Fields() const
        {
            return std::tie(Options.Countdown,
                            Options.Position,
                            Options.Degrees,
                            Options.Percent,
                            Options.TeleportDistance,
                            Options.IncludeSpawned,
                            Options.SpawnTransform,
                            Options.SpawnActive,
                            Sources,
                            StartPlay,
                            RuntimeSpawns,
                            Rate,
                            Name);
        }
    };
} // namespace Kans
