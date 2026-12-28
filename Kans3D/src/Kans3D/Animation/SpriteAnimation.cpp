#include "kspch.h"
#include "SpriteAnimation.h"
#include <yaml-cpp/yaml.h>
#include "Kans3D/Core/Log/Log.h"
namespace Kans
{
    double SpriteMovement::Length() const
    {
        double ticks = 0;
        for (const auto& f : Frames)
            ticks += f.Hold;
        return ticks / Rate;
    }
    const SpriteMovement* SpriteAnimation::Find(const std::string& name) const
    {
        for (const auto& a : Animations)
            if (name.empty() || a.Name == name)
                return &a;
        return nullptr;
    }
    std::string SpriteAnimation::Encode() const
    {
        YAML::Node root;
        root["Folder"]     = Folder;
        root["Animations"] = YAML::Node(YAML::NodeType::Sequence);
        for (const auto& a : Animations)
        {
            YAML::Node row;
            row["Name"]   = a.Name;
            row["Rate"]   = a.Rate;
            row["Loop"]   = int(a.Loop);
            row["First"]  = a.First;
            row["Last"]   = a.Last;
            row["Frames"] = YAML::Node(YAML::NodeType::Sequence);
            for (const auto& f : a.Frames)
            {
                YAML::Node frame;
                frame["Sprite"] = f.Sprite.ToString();
                frame["Hold"]   = f.Hold;
                for (const auto& e : f.Events)
                {
                    YAML::Node cue;
                    cue["Name"] = e.Name;
                    if (e.Number)
                        cue["Number"] = *e.Number;
                    if (!e.Text.empty())
                        cue["Text"] = e.Text;
                    frame["Events"].push_back(cue);
                }
                row["Frames"].push_back(frame);
            }
            root["Animations"].push_back(row);
        }
        return YAML::Dump(root) + "\n";
    }
    Ref<SpriteAnimation> SpriteAnimation::Decode(const std::string& text)
    {
        const YAML::Node root   = YAML::Load(text);
        auto             result = CreateRef<SpriteAnimation>();
        result->Folder          = root["Folder"].as<std::string>("");
        if (!root["Animations"].IsSequence())
            throw std::runtime_error("Expected a list of animations");
        for (const YAML::Node row : root["Animations"])
        {
            SpriteMovement a;
            a.Name  = row["Name"].as<std::string>();
            a.Rate  = row["Rate"].as<double>();
            a.Loop  = SpriteLoop(row["Loop"].as<int>());
            a.First = row["First"].as<size_t>(0);
            a.Last  = row["Last"].as<size_t>(0);
            if (a.Name.empty() || result->Find(a.Name) || !std::isfinite(a.Rate) || a.Rate <= 0 || int(a.Loop) < 0 ||
                int(a.Loop) > 3 || !row["Frames"].IsSequence())
                throw std::runtime_error("Invalid or duplicate animation: " + a.Name);
            for (const YAML::Node frame : row["Frames"])
            {
                SpriteFrame f;
                f.Sprite = AssetID::FromString(frame["Sprite"].as<std::string>());
                f.Hold   = frame["Hold"].as<uint32_t>();
                if (!f.Hold)
                    throw std::runtime_error(a.Name + " frame " + std::to_string(a.Frames.size() + 1) +
                                             ": zero frame duration");
                if (frame["Events"] && !frame["Events"].IsSequence())
                    throw std::runtime_error(a.Name + ": expected frame events");
                for (const YAML::Node cue : frame["Events"])
                {
                    SpriteCue e;
                    e.Name = cue["Name"].as<std::string>();
                    if (cue["Number"])
                        e.Number = cue["Number"].as<double>();
                    if (e.Name.empty() || (e.Number && !std::isfinite(*e.Number)))
                        throw std::runtime_error(a.Name + " frame " + std::to_string(a.Frames.size() + 1) +
                                                 ": invalid event");
                    e.Text = cue["Text"].as<std::string>("");
                    f.Events.push_back(std::move(e));
                }
                a.Frames.push_back(std::move(f));
            }
            if (a.Loop == SpriteLoop::Range && (a.First > a.Last || a.Last >= a.Frames.size()))
                throw std::runtime_error(a.Name + ": invalid loop range");
            result->Animations.push_back(std::move(a));
        }
        return result;
    }
    bool SpriteClock::Play(const std::string& name, bool restart, bool backwards)
    {
        auto clip = Library ? Library->Find(name) : nullptr;
        if (!clip || clip->Frames.empty())
            return false;
        if (Clip == clip && !restart && !Finished)
        {
            Playing = true;
            return true;
        }
        Clip      = clip;
        Playing   = true;
        Returning = false;
        Seek(backwards ? (clip->Loop == SpriteLoop::Range ? clip->Last : clip->Frames.size() - 1) : 0);
        return true;
    }
    void SpriteClock::Seek(size_t index)
    {
        if (!Clip || index >= Clip->Frames.size())
            return;
        ++Revision;
        Frame    = index;
        Elapsed  = 0;
        Entered  = false;
        Finished = false;
        if (Clip->Frames[index].Sprite.IsValid())
            Display = Clip->Frames[index].Sprite;
    }
    double SpriteClock::Time() const
    {
        if (!Clip)
            return 0;
        double t = Elapsed;
        for (size_t i = 0; i < Frame; ++i)
            t += Clip->Frames[i].Hold;
        return t / Clip->Rate;
    }
    void SpriteClock::Step(double seconds, const Notify& notify, std::optional<SpriteLoop> mode)
    {
        StepTime = 0;
        if (!Playing || !Clip || seconds == 0)
            return;
        double left = std::abs(seconds) * Clip->Rate;
        if (!std::isfinite(left))
            return;
        const auto&  a     = *Clip;
        const auto   loop  = mode.value_or(a.Loop);
        const size_t end   = loop == SpriteLoop::Range ? a.Last : a.Frames.size() - 1;
        const size_t begin = loop == SpriteLoop::Range ? a.First : 0;
        // Skip complete event-free cycles for large seeks.
        if (left > 1024 && loop != SpriteLoop::Once && Frame >= begin && Frame <= end)
        {
            double cycle = 0;
            bool   cues  = false;
            for (size_t i = begin; i <= end; ++i)
            {
                cycle += a.Frames[i].Hold;
                if (loop == SpriteLoop::PingPong && i > begin && i < end)
                    cycle += a.Frames[i].Hold;
                cues |= !a.Frames[i].Events.empty();
            }
            if (!notify || !cues)
                left = std::fmod(left, cycle);
        }
        while (Playing)
        {
            const auto& f = a.Frames[Frame];
            if (!Entered)
            {
                Entered      = true;
                auto version = Revision;
                if (notify)
                    for (const auto& e : f.Events)
                        if (!notify(&e) || Revision != version || !Playing)
                            return;
            }
            double remain = f.Hold - Elapsed;
            if (left + 1.e-10 < remain)
            {
                Elapsed += left;
                return;
            }
            if (left - remain == left && remain > 0)
            {
                Playing = false;
                if (Log::GetCoreLogger())
                    CORE_WARN("Sprite animation {} frame {} cannot represent this step", a.Name, Frame + 1);
                return;
            }
            StepTime += remain / a.Rate;
            left -= remain;
            if (left < 0)
                left = 0;
            bool   reverse = (seconds < 0) != Returning;
            size_t next    = Frame;
            if (reverse ? (Frame > begin || (Frame < begin && Frame > 0)) : Frame < end)
                next = reverse ? Frame - 1 : Frame + 1;
            else if (loop == SpriteLoop::Once)
            {
                Finished = true;
                Playing  = false;
                Elapsed  = f.Hold;
                if (notify)
                    notify(nullptr);
                return;
            }
            else if (loop == SpriteLoop::PingPong && end)
            {
                Returning = !Returning;
                next      = reverse ? 1 : end - 1;
            }
            else
                next = reverse ? end : begin;
            Seek(next);
        }
    }
} // namespace Kans