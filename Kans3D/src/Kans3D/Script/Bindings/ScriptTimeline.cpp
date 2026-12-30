#include "kspch.h"
#include "ScriptTimeline.h"
#include <cstring>
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Script/ScriptEngine.h"
namespace Kans::ScriptTimeline
{
    namespace
    {
        struct Event
        {
            uint64_t      Player = 0, Target = 0;
            TimelineEvent Value;
            bool                       Finished = false;
            std::optional<SpriteClock> Sprite;
            const SpriteCue*           Cue       = nullptr;
            bool                       Cancelled = false;
        };
        std::vector<Event> Pending, Frame;
        int32_t KANS_SCRIPT_CALL
        Command(uint64_t id, int32_t op, const char* binding, uint64_t target, double* time) noexcept
        {
            try
            {
                auto scene = ScriptEngine::GetSceneContext();
                auto e     = scene ? scene->GetEntityByUUID(id) : Entity {};
                if (!e || !scene->PrepareTimeline(e))
                    return 0;
                auto p = e.GetComponent<TimelinePlayerComponent>().Player;
                switch (op)
                {
                    case 0:
                        return p->Play();
                    case 1:
                    case 2:
                        // A sprite callback may stop its parent while managed code drains a mixed crossing list.
                        // Leave the established marker-only delivery policy unchanged.
                        if (std::any_of(Frame.begin(), Frame.end(), [id](const Event& event) {
                                return event.Player == id && event.Sprite.has_value();
                            }))
                            for (auto& event : Frame)
                                if (event.Player == id)
                                    event.Cancelled = true;
                        if (op == 2)
                            p->Stop();
                        else
                            p->Pause();
                        return 1;

                    case 3:
                        return time && p->Seek(*time);
                    case 4:
                        return binding && p->SetBinding(binding, UUID(target));
                    case 5:
                        if (time)
                            *time = p->Time();
                        return time ? 1 : 0;
                    case 6:
                        return p->IsPlaying();
                    default:
                        return -1;
                }
            }
            catch (...)
            {
                return -1;
            }
        }
        int32_t KANS_SCRIPT_CALL
        Read(int32_t index, Scripting::TimelineEventData* data, int32_t field, char* buffer, int32_t capacity) noexcept
        {
            try
            {
                if (index < 0 || size_t(index) >= Frame.size())
                    return 0;
                if (!data || field < 0 || field > 3)
                    return -1;
                const auto& e = Frame[index];
                *data = {e.Player, e.Target, e.Value.Time, e.Finished ? 1 : 0, e.Cancelled ? -1 : e.Sprite ? 1 : 0};
                // Managed Drain requests field 3 exactly once at this sprite crossing in the sorted stream.
                if (field == 3)
                {
                    auto scene = ScriptEngine::GetSceneContext();
                    if (e.Sprite && !e.Cancelled && scene && !scene->PendingDestroy(e.Target) &&
                        !scene->PendingDestroy(e.Player) && scene->GetEntityByUUID(e.Target))
                        ScriptEngine::SpriteEvent(e.Target, *e.Sprite, e.Cue);
                    return 1;
                }
                const auto& text = field == 0 ? e.Value.Name : field == 1 ? e.Value.Payload : e.Value.Method;
                if (buffer && capacity > int32_t(text.size()))
                    std::memcpy(buffer, text.c_str(), text.size() + 1);
                return int32_t(text.size() + 1);
            }
            catch (...)
            {
                return -1;
            }
        }
    } // namespace
    void Install(Scripting::NativeApi& api)
    {
        api.TimelineCommand   = Command;
        api.ReadTimelineEvent = Read;
    }
    void Queue(UUID player, UUID target, const TimelineEvent& e, bool finished)
    {
        Pending.push_back({player, target, e, finished});
    }
    void QueueSprite(UUID owner, UUID target, const SpriteClock& clock, const SpriteCue* cue)
    {
        Pending.push_back({owner, target, {}, false, clock, cue});
    }
    void BeginFrame()
    {
        Frame.clear();
        Frame.swap(Pending);
    }
    void RetireSceneEntities(Scene& scene)
    {
        Pending.erase(std::remove_if(Pending.begin(),
                                     Pending.end(),
                                     [&](const Event& event) {
                                         return !scene.GetEntityByUUID(UUID(event.Player)) ||
                                                (event.Target && !scene.GetEntityByUUID(UUID(event.Target)));
                                     }),
                      Pending.end());
    }
    void Reset()
    {
        Pending.clear();
        Frame.clear();
    }
} // namespace Kans::ScriptTimeline
