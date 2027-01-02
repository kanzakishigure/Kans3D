#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <map>
#include "ClothSolver.h"
#include "Kans3D/Physics/Motion/GeometryCache.h"
namespace Kans
{
    class Scene;
    class TimelinePlayer;
    struct TimelineData;
    struct TimelinePlayerComponent;
    struct ClothPlayback
    {
        uint32_t                                    Interval = 15, Budget = 120, Frame = 0, Steps = 0;
        double                                      FPS = 30;
        std::map<uint32_t, ClothRuntime>            Keys;
        ClothRuntime                                Current;
        ClothSettings                               Settings;
        ForceFieldSet                               Fields;
        std::function<void(ClothPlayback&, double)> SampleInputs;
        KANS_API void
        BindInputs(Scene&, UUID, const TimelineData&, const TimelinePlayerComponent&, const TimelinePlayer* = nullptr);
        explicit ClothPlayback(const ClothRuntime& initial, const ClothSettings& settings, double fps = 30) :
            FPS(fps), Current(initial), Settings(settings)
        {
            Current.Stream = CreateRef<DynamicVertexStream>(*initial.Stream);
            Save();
        }
        void Save()
        {
            auto& snapshot  = Keys.insert_or_assign(Frame, Current).first->second;
            snapshot.Stream = CreateRef<DynamicVertexStream>(*Current.Stream);
        }
        // Wall time is never accumulated. Variable editor ticks select an absolute
        // timeline frame, and every intervening frame consumes exactly 1/FPS.
        bool Seek(uint32_t target)
        {
            Steps            = 0;
            auto     it      = std::prev(Keys.upper_bound(target));
            bool     restore = Frame > target || Frame < it->first;
            uint32_t start   = restore ? it->first : Frame;
            if (!Interval || target - start > Budget)
                return false;
            if (restore)
            {
                auto stream     = Current.Stream;
                Current         = it->second;
                auto version    = stream->Version;
                *stream         = *Current.Stream;
                stream->Version = version + 1;
                Current.Stream  = stream;
                Frame           = start;
            }
            while (Frame < target)
            {
                // Split at the solver's fixed boundaries. Clock carries fractional
                // substeps across display frames (e.g. 120 Hz cloth at 29.97 fps).
                double       remaining = 1. / FPS;
                const double step      = 1. / std::clamp(Settings.SubstepRate, 1.f, 1000.f);
                do
                {
                    double dt = SampleInputs ? std::min(remaining, step * (1. - Current.Clock.Alpha(step))) : remaining;
                    if (dt < 1.e-12)
                        dt = std::min(step, remaining);
                    remaining -= dt;
                    if (SampleInputs)
                        SampleInputs(*this, (Frame + 1.) / FPS - remaining);
                    Current.Advance(Settings, Fields, dt, false);
                } while (remaining > 1.e-12);
                ++Frame;
                ++Steps;
                if (Frame % Interval == 0)
                    Save();
            }
            return true;
        }
        Ref<GeometryCache> Bake(uint32_t frames, Ref<GeometryCache> p = {})
        {
            if (!p)
                p = CreateRef<GeometryCache>();
            const auto& d = Current.Stream->Data;
            if (Current.Stream->Section || Current.Mesh->GetData().Sections.size() != 1 ||
                d.Vertices.size() != Current.Mesh->GetData().Vertices.size())
                throw std::runtime_error("Bake requires a single complete mesh section");
            p->Count     = uint32_t(d.Vertices.size());
            p->Indices   = d.Indices;
            p->FPS       = FPS;
            p->Quantized = false;
            std::vector<glm::vec3> points(p->Count);
            for (uint32_t i = uint32_t(p->Frames()); i < frames; ++i)
            {
                if (!Seek(i))
                    throw std::runtime_error("Cloth replay budget exceeded");
                for (size_t j = 0; j < points.size(); ++j)
                {
                    auto a    = Current.Stream->Data.Vertices[j].Position;
                    points[j] = {a[0], a[1], a[2]};
                }
                p->Append(points);
            }
            return p;
        }
    };
} // namespace Kans
