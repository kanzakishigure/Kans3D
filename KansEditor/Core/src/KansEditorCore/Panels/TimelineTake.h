#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <cstdio>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Timeline/Timeline.h"
#include "TakeSettings.h"

namespace Kans
{
    class TimelineTake
    {
    public:
        TakeOptions                 Options;
        std::vector<TakeSource>     Sources;
        TimelineData                Data;
        std::map<std::string, UUID> Entities;
        std::string                 Warning;
        double                      Elapsed = 0;

        KANS_EDITOR_API void   RememberScene(Scene&);
        KANS_EDITOR_API void   Begin(Scene&, double fps);
        KANS_EDITOR_API void   Advance(Scene&);
        KANS_EDITOR_API void   Sample(Scene&, double elapsed);
        static KANS_EDITOR_API std::filesystem::path
                               File(const std::filesystem::path& folder, std::string name, unsigned number);
        KANS_EDITOR_API void   Finish();
        static void Reduce(TimelineCurve&, float tolerance, bool relative = false);
        using Writer = size_t (*)(const void*, size_t, size_t, std::FILE*);
        static KANS_EDITOR_API std::filesystem::path Save(const std::filesystem::path& folder,
                                                          std::string                  name,
                                                          const TimelineData&,
                                                          Writer   write  = std::fwrite,
                                                          unsigned number = 1);

    private:
        struct Stream
        {
            UUID                                  Target  = 0;
            size_t                                Binding = 0, Transform = SIZE_MAX, Active = SIZE_MAX, First = 0;
            TransformComponent                    Previous;
            AssetID                               PreviousSprite, PreviousOutput;
            size_t                                SpriteTrack = SIZE_MAX;
            bool                                  Enabled = false, Ended = false, PendingJump = false;
            std::vector<std::optional<glm::vec4>> Values;
        };
        std::vector<Stream>      Streams;
        std::set<UUID>           Known, EditEntities;
        std::set<UUID>           SpawnedPrefabs;
        size_t                   Omitted = 0;
        std::vector<std::string> OmittedNames;
        void                     Omit(Entity);
        Scene*                   EditScene = nullptr;
        double                   Origin = 0, PreviousTime = 0;
        uint64_t                 Frame = 0;
        void                     Scan(Scene&, UUID, bool initial);
        void                     Add(Scene&, Entity, const TakeSource&, bool spawned);
    };
} // namespace Kans
