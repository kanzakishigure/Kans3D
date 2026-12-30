#pragma once
#include "Kans3D/Animation/SpriteAnimation.h"
#include "Kans3D/Timeline/Timeline.h"
#include "Kans3D/Script/Interop/ScriptInterop.h"
namespace Kans::ScriptTimeline
{
    void Install(Scripting::NativeApi&);
    void Queue(UUID player, UUID target, const TimelineEvent&, bool finished);
    void QueueSprite(UUID, UUID, const SpriteClock&, const SpriteCue*);
    void BeginFrame();
    void RetireSceneEntities(Scene& scene);
    void Reset();
} // namespace Kans::ScriptTimeline
