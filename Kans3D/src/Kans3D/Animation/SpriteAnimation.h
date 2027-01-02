#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include <optional>
#include <vector>
#include "Kans3D/Asset/Asset.h"

namespace Kans
{
    enum class SpriteLoop
    {
        Once,
        Loop,
        PingPong,
        Range
    };
    struct SpriteCue
    {
        std::string           Name;
        std::optional<double> Number;
        std::string           Text;
    };
    struct SpriteFrame
    {
        AssetID                Sprite;
        uint32_t               Hold = 1;
        std::vector<SpriteCue> Events;
    };
    struct SpriteMovement
    {
        std::string              Name;
        double                   Rate = 12;
        SpriteLoop               Loop = SpriteLoop::Loop;
        std::vector<SpriteFrame> Frames;
        size_t                   First = 0, Last = 0;
        double                   Length() const;
    };
    class SpriteAnimation final : public Asset
    {
    public:
        static AssetType            GetStaticType() { return AssetType::SpriteAnimation; }
        AssetType                   GetAssetType() const override { return GetStaticType(); }
        std::vector<SpriteMovement> Animations;
        std::string                 Folder;
        KANS_API const SpriteMovement* Find(const std::string&) const;
        KANS_API std::string Encode() const;
        static KANS_API Ref<SpriteAnimation> Decode(const std::string&);
    };
    struct SpriteClock
    {
        Ref<const SpriteAnimation> Library;
        const SpriteMovement*      Clip    = nullptr;
        size_t                     Frame   = 0;
        double                     Elapsed = 0, StepTime = 0;
        bool                       Playing = false, Finished = false, Returning = false, Entered = false;
        uint64_t                   Revision = 0;
        AssetID                    Display;
        size_t                     WarnedFrame = size_t(-1);
        using Notify                           = std::function<bool(const SpriteCue*)>;
        KANS_API bool   Play(const std::string&, bool restart = true, bool backwards = false);
        KANS_API void   Seek(size_t index);
        KANS_API void   Step(double seconds, const Notify& notify = {}, std::optional<SpriteLoop> mode = {});
        KANS_API double Time() const;
    };
    struct SpriteAnimatorComponent
    {
        AssetID          Asset;
        std::string      Start;
        float            Speed       = 1;
        bool             RandomStart = false, Unscaled = false, PlayOnStart = true, Manual = false;
        Ref<SpriteClock> Player;
        AssetID          TimelineSprite;
        std::string      TimelineMovement;
        size_t           TimelineFrame = 0;
        mutable AssetID  WarnedSprite;
        AssetID          Missing;
        bool             operator==(const SpriteAnimatorComponent& b) const
        {
            return Asset == b.Asset && Start == b.Start && Speed == b.Speed && RandomStart == b.RandomStart &&
                   Unscaled == b.Unscaled && PlayOnStart == b.PlayOnStart && Manual == b.Manual;
        }
        AssetID Current(AssetID fallback) const
        {
            if (TimelineSprite.IsValid())
                return TimelineSprite;
            if (Missing.IsValid())
                return Missing;
            return Player && Player->Display.IsValid() ? Player->Display : fallback;
        }
    };
} // namespace Kans