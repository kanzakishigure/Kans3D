#include "TimelinePanel.h"
#include <exception>
#include <iterator>
#include <set>
#include <stdexcept>
#include <utility>
#include "Kans3D/Renderer/View/Sorting.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "KansEditorCore/Timeline/TimelineTiming.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <misc/cpp/imgui_stdlib.h>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/AudioClipData.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Physics/Cloth/ClothPlayback.h"
#include "Kans3D/Physics/Motion/RigidBake.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Timeline/Import/TimelineImporter.h"
#include "Kans3D/Timeline/TimelinePatternPhase.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/Timeline/TimelineProperty.h"
#include "KansEditorCore/Timeline/TimelineScriptFields.h"
#include "../../Debug/CaptureControls.h"
#include "../../UI/Widgets/CurveEditor.h"
#include "Components/ComponentEditors.h"
#include "KansEditorCore/Audio/AudioMixerEditing.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "TimelineFieldPreview.h"
#include "UI/Fields/AssetChoiceRow.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/TimelineKeys.h"
#include "TimelinePanelControls.h"

namespace Kans
{
    using namespace TimelineControls;

    bool TimelinePanel::AssetCombo(const char* label, AssetType type, AssetID& id)
    {
        if (!PropertyGrid::Row(label))
            return false;
        std::string current = id.IsValid() ? id.ToString() : "(none)";
        for (const auto& choice : m_Choices)
            if (choice.ID == id)
                current = AssetChoiceImport::Get().Label(choice);
        bool changed = false;
        ImGui::PushID(label);
        if (ImGui::BeginCombo("##asset", current.c_str(), ImGuiComboFlags_HeightLarge))
        {
            Picker::Filter();
            for (const auto& choice : m_Choices)
                if (choice.Type == type && Picker::Matches(choice.Name) && AssetChoiceRow(choice, choice.ID == id))
                    id = choice.ID, changed = true;
            AssetFileRows(type, Picker::Matches);
            ImGui::EndCombo();
        }
        ImGui::PopID();
        return changed;
    }

    static bool DrawJointMask(TimelineAnimationSection& clip, const SkeletonAsset* skeleton)
    {
        using EditorTheme::Px;
        bool changed = false;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(1), ImGui::GetStyle().FramePadding.y));
        const float buttons = ImGui::CalcTextSize("Select all").x + ImGui::CalcTextSize("None").x +
                              4 * ImGui::GetStyle().FramePadding.x + Px(4);
        PropertyGrid::SetNextGroupTrailer(buttons);
        bool   open = PropertyGrid::BeginGroup("Joint mask");
        ImVec2 a, b;
        if (PropertyGrid::LastGroupHeading(a, b))
        {
            auto  restore = ImGui::GetCursorScreenPos();
            float y       = a.y + (b.y - a.y - ImGui::GetTextLineHeight()) * .5f;
            ImGui::SetCursorScreenPos({b.x - buttons, y});
            ImGui::BeginDisabled(!skeleton);
            if (ImGui::SmallButton("Select all"))
            {
                clip.Mask.clear();
                for (auto& joint : skeleton->GetData().Joints)
                    clip.Mask.push_back({joint.Path.empty() ? joint.Name : joint.Path});
                changed = true;
            }
            ImGui::EndDisabled();
            DisabledTooltip(!skeleton ? "Bind an actor with a skeleton to select its joints." : nullptr);
            ImGui::SameLine(0, Px(4));
            if (ImGui::SmallButton("None"))
            {
                clip.Mask.clear();
                changed = true;
            }
            if (!clip.Mask.empty())
            {
                auto  badge = std::to_string(clip.Mask.size()) + " modified";
                float x     = b.x - buttons - Px(6) - ImGui::CalcTextSize(badge.c_str()).x;
                if (x < a.x + Px(92))
                {
                    badge = std::to_string(clip.Mask.size());
                    x     = b.x - buttons - Px(8) - ImGui::CalcTextSize(badge.c_str()).x;
                }
                ImGui::GetWindowDrawList()->AddText({x, y}, Color(EditorTheme::Colors().AccentHover), badge.c_str());
            }
            ImGui::SetCursorScreenPos(restore);
        }
        ImGui::PopStyleVar();
        if (!open)
            return changed;
        PropertyGrid::BeginFree();
        if (!skeleton)
            ImGui::TextColored(EditorTheme::Colors().Warning, "Missing mask skeleton");
        else
        {
            auto& rig = skeleton->GetData();
            if (ImGui::BeginTable("##mask", 2, ImGuiTableFlags_BordersInnerH))
            {
                ImGui::TableSetupColumn("Include", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn(
                    "With children", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("With children").x + Px(8));
                ImGui::TableHeadersRow();
                std::vector<std::vector<int>> children(rig.Joints.size() + 1);
                for (int j = 0; j < int(rig.Joints.size()); ++j)
                    children[rig.Joints[j].Parent + 1].push_back(j);
                ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, Px(12));
                auto branch = [&](auto&& self, int parent) -> void {
                    for (int j : children[parent + 1])
                    {
                        auto& joint = rig.Joints[j];
                        ImGui::PushID(j);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        bool leaf = children[j + 1].empty();
                        if (CaptureControls::Items && !leaf)
                            CaptureControls::Record(joint.Name.c_str(), ImGui::GetID("##joint"));
                        bool expanded =
                            ImGui::TreeNodeEx("##joint",
                                              ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow |
                                                  (leaf ? ImGuiTreeNodeFlags_Leaf : 0));
                        ImGui::SameLine(0, 0);
                        auto it = std::find_if(clip.Mask.begin(), clip.Mask.end(), [&](auto& entry) {
                            return rig.FindJoint(entry.Joint) == j;
                        });
                        bool on = it != clip.Mask.end();
                        if (ImGui::Checkbox(joint.Name.c_str(), &on))
                        {
                            if (on)
                            {
                                clip.Mask.push_back({joint.Path.empty() ? joint.Name : joint.Path});
                                it = clip.Mask.end() - 1;
                            }
                            else
                                clip.Mask.erase(it);
                            changed = true;
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("%s", joint.Name.c_str());
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetCursorPosX(
                            ImGui::GetCursorPosX() +
                            std::max(0.f, (ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight()) * .5f));
                        bool descendants = on && it->IncludeChildren;
                        ImGui::BeginDisabled(!on || leaf);
                        if (ImGui::Checkbox("##children", &descendants))
                        {
                            it->IncludeChildren = descendants;
                            changed             = true;
                        }
                        ImGui::EndDisabled();
                        DisabledTooltip(leaf ? "Choose a joint with children." :
                                        !on  ? "Select the joint first." :
                                               nullptr);
                        if (expanded)
                        {
                            ImGui::TableSetColumnIndex(0);
                            self(self, j);
                            ImGui::TreePop();
                        }
                        ImGui::PopID();
                    }
                };
                branch(branch, -1);
                ImGui::PopStyleVar();
                ImGui::EndTable();
            }
            for (auto& property : rig.ShapeKeys)
            {
                auto it = std::find(clip.Properties.begin(), clip.Properties.end(), property.Name);
                bool on = it != clip.Properties.end();
                ImGui::PushID(&property);
                if (ImGui::Checkbox(property.Name.c_str(), &on))
                {
                    if (on)
                        clip.Properties.push_back(property.Name);
                    else
                        clip.Properties.erase(it);
                    changed = true;
                }
                ImGui::PopID();
            }
        }
        PropertyGrid::EndFree();
        PropertyGrid::EndGroup();
        return changed;
    }

    void TimelinePanel::AddPatternClip(size_t track)
    {
        auto&               clips = m_Data.Patterns.at(track).Clips;
        TimelinePatternClip clip;
        clip.Start = m_Time < m_Data.Length ? std::max(0.0, Snap(m_Time)) : 0;
        if (clip.Start >= m_Data.Length)
            clip.Start = 0;
        clip.End                = m_Data.Length;
        clip.Pattern.Curve.Keys = {{0, glm::vec4(0)}, {.5, glm::vec4(1)}, {1, glm::vec4(0)}};
        clips.push_back(clip);
        Single({RowKind::Pattern, track, clips.size() - 1, clip.Start, clip.End});
        Changed();
    }

    bool TimelinePanel::BakePattern(size_t index, size_t item)
    {
        if (IsReadOnly() || index >= m_Data.Patterns.size())
            return false;
        auto& track = m_Data.Patterns[index];
        if (track.Members.empty() || item >= track.Clips.size() || ValidateTimeline(m_Data).index())
            return false;
        auto& clip  = track.Clips[item];
        for (size_t row = index; row < m_Data.Patterns.size(); ++row)
        {
            const auto& lower = m_Data.Patterns[row];
            if (lower.Path != track.Path || std::none_of(lower.Members.begin(), lower.Members.end(),
                [&](const auto& id) { return std::find(track.Members.begin(), track.Members.end(), id) != track.Members.end(); }))
                continue;
            for (size_t j = 0; j < (row == index ? item : lower.Clips.size()); ++j)
            {
                const auto& other = lower.Clips[j];
                if (other.Start < clip.End && clip.Start < other.End)
                {
                    m_Status = "Bake pattern track " + std::to_string(row + 1) + ", clip " +
                               std::to_string(j + 1) + " (" + lower.Path + ") first";
                    return false;
                }
            }
        }
        auto  asset = clip.Preset.IsValid() ? ChildAsset(clip.Preset) : nullptr;
        if (clip.Preset.IsValid() && (!asset || !asset->GetData().PatternPreset))
            return false;
        auto& pattern = asset ? *asset->GetData().PatternPreset : clip.Pattern;
        StopPreview();
        auto properties = m_Data.Properties;
        TimelinePhaseCache cache;
        const auto& phases = cache.Get(pattern, track.Members.size());
        for (size_t i = 0; i < track.Members.size(); ++i)
        {
            auto&     id = track.Members[i];
            auto      e  = BoundEntity(id);
            glm::vec4 base {};
            if (!e || !TimelineProperty(*GetScene(), e, track.Path, base, false))
                return false;
            auto found = std::find_if(properties.begin(), properties.end(), [&](auto& tr) {
                return tr.Binding == id && tr.Path == track.Path;
            });
            if (found == properties.end())
            {
                properties.push_back({id, track.Path});
                found = std::prev(properties.end());
            }
            const TimelineCurve* underlying = &found->Curve;
            if (underlying->Keys.empty())
                for (auto& tr : m_Data.Transforms)
                    if (tr.Binding == id && !tr.Relative)
                    {
                        if (track.Path == "Transform.Rotation")
                            underlying = &tr.Rotation;
                        if (track.Path == "Transform.Position")
                            underlying = &tr.Position;
                        if (track.Path == "Transform.Scale")
                            underlying = &tr.Scale;
                    }
            double delay  = phases[i];
            auto   sample = [&](double t) {
                auto lower = underlying->Sample(t, base);
                return clip.Apply(pattern, m_Data.Tempo, t, delay, lower, m_Data.Length);
            };
            // Split at tempo and envelope boundaries, then refine curved and discontinuous segments.
            std::set<double> times {0, clip.Start, clip.End, m_Data.Length};
            for (auto& key : underlying->Keys)
                times.insert(key.Time);
            for (auto& marker : m_Data.Tempo)
                if (marker.Time > clip.Start && marker.Time < clip.End)
                    times.insert(marker.Time);
            if (clip.BlendIn < clip.End - clip.Start)
                times.insert(clip.Start + clip.BlendIn);
            if (clip.BlendOut < clip.End - clip.Start)
                times.insert(clip.End - clip.BlendOut);
            double rate = 1;
            for (auto& marker : m_Data.Tempo)
                rate = std::max(rate, marker.BPM / 60);
            double step = std::min(1 / m_Data.FrameRate, pattern.Period * clip.PeriodScale / (32 * rate));
            if ((clip.End - clip.Start) / step > 500000)
                return false;
            for (size_t j = 1; clip.Start + j * step < clip.End; ++j)
                times.insert(clip.Start + j * step);
            // Include each authored phase even when the pulse is narrower than one frame.
            double cursor = clip.Start, phase = clip.PhaseOffset - delay;
            double bpm = m_Data.Tempo.empty() ? 60 : m_Data.Tempo.front().BPM;
            auto segment = [&](double end) {
                double duration = pattern.Period * clip.PeriodScale * 60 / bpm;
                double cycles = (end - cursor) / duration;
                phase -= std::floor(phase);
                for (int cycle = 0; cycle <= cycles + 1; ++cycle)
                    for (auto& key : pattern.Curve.Keys)
                    {
                        double t = cursor + (cycle + key.Time - phase) * duration;
                        if (t > cursor && t < end)
                            times.insert(t);
                        if (times.size() >= 1000000)
                            return false;
                    }
                phase += cycles;
                cursor = end;
                return true;
            };
            for (auto& marker : m_Data.Tempo)
            {
                if (marker.Time >= clip.End)
                    break;
                if (marker.Time > cursor && !segment(marker.Time))
                    return false;
                bpm = marker.BPM;
            }
            if (!segment(clip.End))
                return false;
            TimelineCurve result;
            result.Keys.push_back({0, sample(0)});
            auto append = [&](auto&& self, double t, glm::vec4 value, int depth) -> void {
                if (result.Keys.size() > 1000000)
                    return;
                auto   a   = result.Keys.back();
                double mid = (a.Time + t) * .5;
                if (depth && mid > a.Time && mid < t && glm::length(sample(mid) - (a.Value + value) * .5f) > .0001f)
                {
                    self(self, mid, sample(mid), depth - 1);
                    self(self, t, value, depth - 1);
                }
                else
                    result.Keys.push_back({t, value});
            };
            for (double t : times)
                if (t > 0)
                    append(append, t, sample(t), 32);
            if (result.Keys.size() > 1000000)
                return false;
            found->Curve = std::move(result);
        }
        m_History.Settle(m_Data, false);
        m_Data.Properties = std::move(properties);
        track.Clips.erase(track.Clips.begin() + item);
        Single({});
        Changed();
        m_History.Settle(m_Data, false);
        return true;
    }

    void TimelinePanel::DrawInspector()
    {
        bool       changed = false;
        if (!m_Items.empty())
        {
            DrawBatch();
            return;
        }
        auto&      s       = m_Selected;
        const auto time    = [&](const char* label, double& value) {
            float v = float(value);
            if (PropertyGrid::Float(label, v, 0.01f, 0.0f, float(m_Data.Length), "%.3f s"))
                value = std::clamp(double(v), 0.0, m_Data.Length), changed = true;
        };
        auto drawCurve = [&](TimelineCurve& curve, int width, const std::string& type) {
            if (m_Data.Length <= 0)
                return;
            // CurveEditor uses normalized time. Slopes are derivatives with respect to that time.
            auto normalized = curve;
            for (auto& key : normalized.Keys)
            {
                key.Time /= m_Data.Length;
                key.InTangent *= float(m_Data.Length);
                key.OutTangent *= float(m_Data.Length);
            }
            PropertyGrid::BeginFree();
            const bool edited = CurveEditor::Draw(
                "##curve", normalized, width, {}, .01f, "Start", "End", &s.Item, m_Time / m_Data.Length);
            PropertyGrid::EndFree();
            if (edited)
            {
                for (auto& key : normalized.Keys)
                {
                    key.Time *= m_Data.Length;
                    key.InTangent /= float(m_Data.Length);
                    key.OutTangent /= float(m_Data.Length);
                    if (type == "bool" || type == "int")
                    {
                        key.Interpolation = TimelineInterpolation::Constant;
                        key.Value.x       = type == "bool" ? float(key.Value.x >= .5f) :
                                                             std::clamp(std::round(key.Value.x), -16777216.f, 16777216.f);
                    }
                    else if (s.Kind == RowKind::Fade)
                        key.Value.x = std::clamp(key.Value.x, 0.f, 1.f);
                }
                curve   = std::move(normalized);
                changed = true;
            }
            s.Time = curve.Keys[s.Item].Time;
        };
        const auto curveKey = [&](TimelineKey& key, int channels, bool angles = false) {
            // Angles are stored in radians and shown in degrees.
            const float unit = angles ? glm::degrees(1.0f) : 1.0f, step = angles ? 0.5f : 0.01f;
            const auto  row  = [&](const char* label, const char* id, glm::vec4& value, const char* format) {
                glm::vec4 shown = value * unit;
                if (!PropertyGrid::Row(label))
                    return;
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragScalarN(id, ImGuiDataType_Float, &shown.x, channels, step, nullptr, nullptr, format))
                    value = shown / unit, changed = true;
            };
            row("Value", "##value", key.Value, angles ? "%.2f°" : nullptr);
            const char* modes[] {"Constant", "Linear", "Bezier"};
            int         mode = int(key.Interpolation);
            if (PropertyGrid::Combo("Interpolation", modes, 3, mode))
                key.Interpolation = TimelineInterpolation(mode), changed = true;
            if (key.Interpolation == TimelineInterpolation::Bezier)
            {
                // Slopes (value per second) leaving this key and arriving at it.
                row("Out slope", "##out", key.OutTangent, angles ? "%.2f°/s" : nullptr);
                row("In slope", "##in", key.InTangent, angles ? "%.2f°/s" : nullptr);
            }
        };
        auto  number = [&](const char* label, double& value, float low, float high) {
            float v = float(value);
            if (PropertyGrid::Float(label, v, .01f, low, high, "%.4f"))
                value = std::clamp(v, low, high), changed = true;
        };
        auto patternEditor = [&](TimelinePattern* pattern, int width, double phase, bool angles = false) {
            if (PropertyGrid::BeginGroup("Distribution"))
            {
                number(m_Data.PatternPreset ? "Period" : m_Data.Tempo.empty() ? "Seconds" : "Beats", pattern->Period, .001f, 10000);
                number("Spread", pattern->Spread, -1000, 1000);
                const char* orders[] = {
                    "Forward", "Reverse", "From centre", "To centre", "Alternating", "Random"};
                int order = int(pattern->Order);
                if (PropertyGrid::Combo("Order", orders, 6, order))
                    pattern->Order = PatternOrder(order), changed = true;
                if (PropertyGrid::Row("Group size") &&
                    ImGui::InputScalar("##group", ImGuiDataType_U32, &pattern->GroupSize))
                    pattern->GroupSize = std::max(1u, pattern->GroupSize), changed = true;
                if (pattern->Order == PatternOrder::Random && PropertyGrid::Row("Seed"))
                    changed |= ImGui::InputScalar("##seed", ImGuiDataType_U32, &pattern->Seed);
                const char* modes[] = {"Replace", "Multiply", "Add"};
                int         mode    = int(pattern->Combine);
                if (PropertyGrid::Combo("Combine", modes, 3, mode))
                    pattern->Combine = PatternCombine(mode), changed = true;
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Period curve"))
            {
                auto& keys = pattern->Curve.Keys;
                width = width ? width : 4;
                PropertyGrid::BeginFree();
                changed |= CurveEditor::Draw("##period", pattern->Curve, width, {}, .01f, "0", "1", &m_PatternKey, phase);
                m_Layout.PatternCurve = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
                PropertyGrid::EndFree();
                PropertyGrid::EndGroup();
                if (!keys.empty() && PropertyGrid::BeginGroup("Selected key"))
                {
                    m_PatternKey = std::min(m_PatternKey, keys.size() - 1);
                    auto& key = keys[m_PatternKey];
                    float pos = float(key.Time);
                    if (PropertyGrid::Float("Phase", pos, .001f, 0, 1, "%.4f") && pos >= 0 && pos <= 1 &&
                        (!m_PatternKey || keys[m_PatternKey - 1].Time < pos) &&
                        (m_PatternKey + 1 == keys.size() || pos < keys[m_PatternKey + 1].Time))
                        key.Time = pos, changed = true;
                    curveKey(key, width, angles);
                    if (keys.size() > 1 && PropertyGrid::Row("") && ImGui::Button(ICON_FA_TRASH " Remove key"))
                        keys.erase(keys.begin() + m_PatternKey), changed = true;
                    PropertyGrid::EndGroup();
                }
            }
        };
        if (m_Data.PatternPreset)
        {
            patternEditor(&*m_Data.PatternPreset, 4, -1);
            if (changed)
                Changed();
            return;
        }
        if (!s.Valid())
        {
            ImGui::TextDisabled("Select a key, clip, range, event or cut.");
            ImGui::Spacing();
            if (PropertyGrid::BeginGroup("Bindings"))
            {
                for (auto& b : m_Data.Bindings)
                {
                    ImGui::PushID(b.ID.c_str());
                    if (PropertyGrid::Row(b.ID.c_str()))
                    {
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        changed |= ImGui::InputText("##name", &b.Name);
                    }
                    ImGui::PopID();
                }
                PropertyGrid::EndGroup();
            }
        }
        else
            switch (s.Kind)
            {
                case RowKind::Pattern: {
                    auto& track   = m_Data.Patterns[s.Track];
                    auto& members = track.Members;
                    if (PropertyGrid::BeginGroup("Pattern track"))
                    {
                        if (PropertyGrid::Row("Property"))
                        {
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            bool open = ImGui::BeginCombo("##path", PropertyLabel(track.Path).c_str());
                            m_Layout.PatternProperty = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
                            if (open)
                            {
                                for (auto& path : CommonProperties(members))
                                    if (ImGui::Selectable((PropertyLabel(path) + "##" + path).c_str(), path == track.Path))
                                        track.Path = path, changed = true;
                                ImGui::EndCombo();
                            }
                        }
                        if (PropertyGrid::Row("Clips") && ImGui::Button("Add at playhead"))
                            AddPatternClip(s.Track);
                        PropertyGrid::EndGroup();
                    }
                    TimelinePattern*         pattern = nullptr;
                    Ref<const TimelineAsset> asset;
                    if (s.Item < track.Clips.size())
                    {
                        auto& c      = track.Clips[s.Item];
                        if (PropertyGrid::BeginGroup("Pattern clip"))
                        {
                            time("Start", c.Start);
                            time("End", c.End);
                            time("Blend in", c.BlendIn);
                            time("Blend out", c.BlendOut);
                            changed |= PropertyGrid::Float("Weight", c.Weight, .01f, 0, 1, "%.3f");
                            number("Period scale", c.PeriodScale, .001f, 1000);
                            number("Phase offset", c.PhaseOffset, -1000, 1000);
                            if (PropertyGrid::Row("Preset"))
                            {
                                std::string label = c.Preset.IsValid() ? "Unavailable" : "Inline";
                                for (auto& choice : m_Choices)
                                    if (choice.ID == c.Preset)
                                        label = AssetChoiceImport::Get().Label(choice);
                                ImGui::SetNextItemWidth(-FLT_MIN);
                                if (ImGui::BeginCombo("##preset", label.c_str()))
                                {
                                    if (ImGui::Selectable("Inline", !c.Preset.IsValid()))
                                    {
                                        if (auto source = ChildAsset(c.Preset);
                                            source && source->GetData().PatternPreset)
                                            c.Pattern = *source->GetData().PatternPreset;
                                        c.Preset = {};
                                        changed  = true;
                                    }
                                    for (auto& choice : m_Choices)
                                        if (choice.Type == AssetType::Timeline && choice.ID != m_Asset)
                                            if (auto source = ChildAsset(choice.ID);
                                                source && source->GetData().PatternPreset &&
                                                AssetChoiceRow(choice, choice.ID == c.Preset))
                                                c.Preset = choice.ID, changed = true;
                                    ImGui::EndCombo();
                                }
                            }
                            if (!c.Preset.IsValid() && PropertyGrid::Row("Library"))
                            {
                                if (ImGui::Button("Save preset"))
                                {
                                    m_PresetName = PropertyLabel(track.Path) + " pattern";
                                    ImGui::OpenPopup("Save pattern");
                                }
                                if (ImGui::BeginPopup("Save pattern"))
                                {
                                    ImGui::InputText("Name", &m_PresetName);
                                    auto path = m_File.parent_path() / (m_PresetName + ".timeline");
                                    bool valid = !m_PresetName.empty() && m_PresetName.find_first_of("/\\:*?\"<>|") == std::string::npos;
                                    if (valid && std::filesystem::exists(path))
                                        ImGui::TextDisabled("Name already in use"), valid = false;
                                    ImGui::BeginDisabled(!valid);
                                    if (ImGui::Button("Save"))
                                    {
                                        TimelineData data;
                                        data.Length = 1;
                                        data.PatternPreset = c.Pattern;
                                        try
                                        {
                                            if (m_File.empty())
                                                throw std::runtime_error("Save the timeline first.");
                                            if (auto error = WriteEditorSource(
                                                    path, TimelineImporter::SerializeSource(data), false))
                                                throw std::runtime_error(error->Message);
                                            m_Status = BuildSavedSource(m_Service, path);
                                        }
                                        catch (const std::exception& error)
                                        {
                                            m_Status = "Cannot save pattern. " + std::string(error.what());
                                        }
                                        ImGui::CloseCurrentPopup();
                                    }
                                    ImGui::EndDisabled();
                                    DisabledTooltip(!valid ? "Enter an unused file name without path separators." :
                                                             nullptr);
                                    ImGui::EndPopup();
                                }
                            }
                            bool bake = PropertyGrid::Row("Convert") && ImGui::Button("Bake to keys");
                            PropertyGrid::EndGroup();
                            if (bake)
                            {
                                m_Status.clear();
                                if (!BakePattern(s.Track, s.Item) && m_Status.empty())
                                    m_Status = "Check members, property and clip settings before baking";
                                return;
                            }
                        }
                        if (c.Preset.IsValid())
                            asset = ChildAsset(c.Preset);
                        else
                            pattern = &c.Pattern;
                        TimelinePattern copy;
                        if (asset && asset->GetData().PatternPreset)
                        {
                            copy = *asset->GetData().PatternPreset;
                            pattern = &copy;
                            if (ImGui::Button("Edit preset"))
                                m_EditPreset = c.Preset;
                            m_Layout.EditPreset = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
                            ImGui::SameLine();
                            if (ImGui::Button("Make inline"))
                            {
                                c.Pattern = copy;
                                c.Preset = {};
                                changed = true;
                            }
                        }
                        if (pattern)
                        {
                            double t = TimelineMap(m_Data.Warp, m_Follow.GetMode() == TimelineFollow::Mode::Following ?
                                                              m_Follow.Time() : m_Time);
                            double phase = TimelineRange{c.Start, c.End}.Contains(t, m_Data.Length) ?
                                TimelinePatternPhase(c, *pattern, m_Data.Tempo, t, pattern->Phase(0, members.size())) : -1;
                            ImGui::BeginDisabled(c.Preset.IsValid());
                            patternEditor(pattern, members.empty() ? 4 : PropertyWidth({members.front(), track.Path}), phase, IsAngle(track.Path));
                            ImGui::EndDisabled();
                            if (asset)
                                pattern = nullptr;
                        }
                    }
                    if (PropertyGrid::BeginGroup("Members"))
                    {
                        auto add = [&](const std::string& id) {
                            if (std::find(members.begin(), members.end(), id) == members.end())
                            {
                                members.push_back(id);
                                auto paths = CommonProperties(members);
                                if (!paths.empty() && (members.size() == 1 || std::find(paths.begin(), paths.end(), track.Path) == paths.end()))
                                    track.Path = paths.front();
                                changed = true;
                            }
                        };
                        if (PropertyGrid::Row("Binding") && ImGui::BeginCombo("##add", "Add member"))
                        {
                            for (auto& b : m_Data.Bindings)
                                if (ImGui::Selectable(b.Name.c_str()))
                                    add(b.ID);
                            ImGui::EndCombo();
                        }
                        if (PropertyGrid::Row("") && ImGui::Button("Add selected entities"))
                        {
                            bool empty = members.empty();
                            AddMembers(members);
                            auto paths = CommonProperties(members);
                            if (!paths.empty() && (empty || std::find(paths.begin(), paths.end(), track.Path) == paths.end()))
                                track.Path = paths.front();
                            changed = true;
                        }
                        const auto* preview =
                            asset && asset->GetData().PatternPreset ? &*asset->GetData().PatternPreset : pattern;
                        for (size_t i = 0; i < members.size(); ++i)
                        {
                            ImGui::PushID(int(i));
                            bool remove = false;
                            auto entry = std::find_if(m_Data.Bindings.begin(), m_Data.Bindings.end(),
                                                      [&](auto& b) { return b.ID == members[i]; });
                            if (PropertyGrid::Row(entry == m_Data.Bindings.end() ? members[i].c_str() : entry->Name.c_str()))
                            {
                                if (preview)
                                {
                                    double phase = m_GhostPhases.Get(*preview, members.size())[i];
                                    float  ghost[64];
                                    for (int j = 0; j < 64; ++j)
                                    {
                                        double x = j / 64.0 - phase + track.Clips[s.Item].PhaseOffset;
                                        ghost[j] = preview->Curve.Sample(x - std::floor(x)).x;
                                    }
                                    ImGui::PlotLines("##phase",
                                                     ghost,
                                                     64,
                                                     0,
                                                     nullptr,
                                                     FLT_MAX,
                                                     FLT_MAX,
                                                     {std::max(12.f, ImGui::GetContentRegionAvail().x - 3 * (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x)), ImGui::GetFrameHeight()});
                                    if (ImGui::IsItemHovered())
                                        ImGui::SetTooltip("Delay %.4f periods", phase);
                                    ImGui::SameLine();
                                }
                                if (ImGui::ArrowButton("up", ImGuiDir_Up) && i)
                                    std::swap(members[i], members[i - 1]), changed = true;
                                ImGui::SameLine();
                                if (ImGui::ArrowButton("down", ImGuiDir_Down) && i + 1 < members.size())
                                    std::swap(members[i], members[i + 1]), changed = true;
                                ImGui::SameLine();
                                remove = ImGui::Button(ICON_FA_XMARK, {ImGui::GetFrameHeight(), ImGui::GetFrameHeight()});
                            }
                            ImGui::PopID();
                            if (remove)
                            {
                                members.erase(members.begin() + i);
                                changed = true;
                                break;
                            }
                        }
                        PropertyGrid::EndGroup();
                    }
                    break;
                }
                case RowKind::Fade:
                    if (PropertyGrid::BeginGroup("Fade"))
                    {
                        auto& fade = *m_Data.Fade;
                        changed |= PropertyGrid::Color3("Color", fade.Color);
                        drawCurve(fade.Curve, 1, {});
                        auto& key = fade.Curve.Keys[s.Item];
                        time("Time", key.Time);
                        curveKey(key, 1);
                        key.Value.x = std::clamp(key.Value.x, 0.f, 1.f);
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Warp:
                    if (PropertyGrid::BeginGroup("Time warp"))
                    {
                        auto& key = m_Data.Warp.Keys[s.Item];
                        time("Time", key.Time);
                        curveKey(key, 1);
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Subsequence: {
                    auto& section = m_Data.Subsequences[s.Track];
                    if (PropertyGrid::BeginGroup("Timing##sequence"))
                    {
                        time("Start", section.Start);
                        time("End", section.End);
                        auto scalar = [&](const char* name, double& value) {
                            float v = float(value);
                            if (PropertyGrid::Float(name, v, .01f, 0, 36000, "%.3f"))
                                value = v, changed = true;
                        };
                        scalar("Trim in", section.TrimIn);
                        scalar("Trim out", section.TrimOut);
                        scalar("Rate", section.Rate);
                        if (PropertyGrid::Row("Loops (0 = fill)"))
                        {
                            int loops = int(section.Loops);
                            if (ImGui::InputInt("##loops", &loops))
                                section.Loops = unsigned(std::max(0, loops)), changed = true;
                        }
                        changed |= PropertyGrid::Checkbox("Hold", section.Hold);
                        PropertyGrid::EndGroup();
                    }
                    if (PropertyGrid::BeginGroup("Bindings##sequence"))
                    {
                        if (auto asset = ChildAsset(section.Child))
                        {
                            ImGui::PushID(int(s.Track));
                            for (auto& binding : asset->GetData().Bindings)
                            {
                                ImGui::PushID(binding.ID.c_str());
                                auto&       key     = binding.ID;
                                auto        host    = section.Bindings.find(key);
                                auto        entity  = section.Entities.find(key);
                                auto        pending = ImGui::GetID("pendingEntity");
                                auto*       storage = ImGui::GetStateStorage();
                                bool        direct  = entity != section.Entities.end() ||
                                                      (host == section.Bindings.end() && storage->GetBool(pending));
                                std::string current = direct                         ? "Entity" :
                                                      host == section.Bindings.end() ? "Inherit" :
                                                                                       host->second;
                                for (auto& b : m_Data.Bindings)
                                    if (host != section.Bindings.end() && host->second == b.ID)
                                        current = b.Name;
                                if (PropertyGrid::Row((binding.Name + " override").c_str()) &&
                                    ImGui::BeginCombo("##binding", current.c_str()))
                                {
                                    if (ImGui::Selectable("Inherit", !direct && host == section.Bindings.end()))
                                    {
                                        section.Bindings.erase(key);
                                        section.Entities.erase(key);
                                        storage->SetBool(pending, false);
                                        direct  = false;
                                        changed = true;
                                    }
                                    if (ImGui::Selectable("Entity", direct))
                                    {
                                        section.Bindings.erase(key);
                                        storage->SetBool(pending, true);
                                        direct  = true;
                                        changed = true;
                                    }
                                    for (auto& b : m_Data.Bindings)
                                        if (ImGui::Selectable(b.Name.c_str()))
                                        {
                                            section.Bindings[key] = b.ID;
                                            section.Entities.erase(key);
                                            storage->SetBool(pending, false);
                                            direct  = false;
                                            changed = true;
                                        }
                                    ImGui::EndCombo();
                                }
                                if (direct)
                                {
                                    uint64_t id = section.Entities.count(key) ? uint64_t(section.Entities.at(key)) : 0;
                                    if (ComponentEditors::EntityField(
                                            "Entity", id, GetScene(), {}, "(none)"))
                                    {
                                        if (id)
                                            section.Entities[key] = id;
                                        else
                                            section.Entities.erase(key);
                                        storage->SetBool(pending, !id);
                                        changed = true;
                                    }
                                }
                                ImGui::PopID();
                            }
                            ImGui::PopID();
                        }
                        PropertyGrid::EndGroup();
                    }
                    if (PropertyGrid::BeginGroup("Time warp##sequence"))
                    {
                        if (PropertyGrid::Row("Keys") && ImGui::Button("Add key"))
                        {
                            auto length = std::max(0., section.End - section.Start);
                            if (section.Warp.Keys.empty())
                            {
                                SetKey(section.Warp, 0, glm::vec4(0));
                                SetKey(section.Warp, length, glm::vec4(float(length)));
                            }
                            auto t = std::clamp(TimelineMap(m_Data.Warp, m_Time) - section.Start, 0., length);
                            SetKey(section.Warp, t, glm::vec4(float(TimelineMap(section.Warp, t))));
                            changed = true;
                        }
                        for (size_t i = 0; i < section.Warp.Keys.size(); ++i)
                        {
                            ImGui::PushID(int(i));
                            auto& key = section.Warp.Keys[i];
                            time("Time", key.Time);
                            curveKey(key, 1);
                            bool remove = PropertyGrid::Row("Key") && ImGui::Button("Remove");
                            ImGui::PopID();
                            if (remove)
                            {
                                section.Warp.Keys.erase(section.Warp.Keys.begin() + i);
                                changed = true;
                                break;
                            }
                        }
                        PropertyGrid::EndGroup();
                    }
                    break;
                }
                case RowKind::Transform: {
                    auto& track = m_Data.Transforms[s.Track];
                    if (PropertyGrid::BeginGroup("Transform key"))
                    {
                        double t = s.Time;
                        time("Time", t);
                        if (t != s.Time)
                        {
                            for (auto* curve : {&track.Position, &track.Rotation, &track.Scale})
                                if (auto* key = KeyAt(*curve, s.Time))
                                    key->Time = t, SortKeys(*curve);
                            s.Time = t;
                        }
                        changed |= PropertyGrid::Checkbox("Relative", track.Relative);
                        const char*    names[] {"Position", "Rotation", "Scale"};
                        TimelineCurve* curves[] {&track.Position, &track.Rotation, &track.Scale};
                        for (int i = 0; i < 3; ++i)
                            if (auto* key = KeyAt(*curves[i], s.Time))
                            {
                                ImGui::PushID(i);
                                PropertyGrid::Text(names[i], "", true);
                                curveKey(*key, 3, i == 1);
                                ImGui::PopID();
                            }
                        PropertyGrid::EndGroup();
                    }
                    break;
                }
                case RowKind::Property:
                    if (PropertyGrid::BeginGroup(m_Data.Properties[s.Track].Path.c_str()))
                    {
                        auto& track = m_Data.Properties[s.Track];
                        if (!track.FieldType.empty())
                            drawCurve(track.Curve, FieldWidth(track.FieldType), track.FieldType);
                        auto& key   = track.Curve.Keys[s.Item];
                        time("Time", key.Time);
                        int components = 4;
                        if (const auto names = MaterialParameterPath(track.Path); names && GetScene())
                            if (const auto* p = GetScene()->FindMaterialParameter(names->first, names->second);
                                p && p->Type == MaterialParameterType::Scalar)
                                components = 1;
                        if (track.Path == "Transform.SortingLayer" || track.Path == "Line.SortingLayer" ||
                            track.Path == "Trail.SortingLayer")
                        {
                            const auto& sorting = KansFileSystem::Sorting();
                            const auto  id      = uint32_t(key.Value.x) | (uint32_t(key.Value.y) << 16);
                            if (PropertyGrid::Row("Layer") &&
                                ImGui::BeginCombo("##SortingLayer", sorting.Layers[sorting.Rank(id)].Name.c_str()))
                            {
                                for (const auto& layer : sorting.Layers)
                                    if (ImGui::Selectable(layer.Name.c_str(), layer.ID == id))
                                    {
                                        key.Value.x = float(layer.ID & 65535u);
                                        key.Value.y = float(layer.ID >> 16);
                                        changed     = true;
                                    }
                                ImGui::EndCombo();
                            }
                        }
                        else if (track.Path == "Transform.MaskInteraction" || track.Path == "Line.MaskInteraction" ||
                                 track.Path == "Trail.MaskInteraction")
                        {
                            const char* choices[] = {"None", "Visible inside", "Visible outside"};
                            int         choice    = int(key.Value.x);
                            if (PropertyGrid::Combo("Mask", choices, 3, choice))
                                key.Value.x = float(choice), changed = true;
                        }
                        else if (track.Path == "Transform.SortingOrder" || track.Path == "Line.SortingOrder" ||
                                 track.Path == "Trail.SortingOrder")
                        {
                            int order = int(std::clamp(double(key.Value.x), double(INT32_MIN), double(INT32_MAX)));
                            if (PropertyGrid::Row("Order") && ImGui::InputInt("##Order", &order))
                                key.Value.x = float(order), changed = true;
                        }
                        else if (key.Sprite && track.Path == "Camera.Output")
                            changed |= AssetCombo("Texture", AssetType::Texture, *key.Sprite);
                        else if (key.Sprite)
                            changed |= AssetCombo("Sprite", AssetType::Sprite, *key.Sprite);
                        else if (track.FieldType == "bool")
                        {
                            bool value = key.Value.x != 0;
                            if (PropertyGrid::Checkbox("Value", value))
                                key.Value.x = value ? 1.f : 0.f, changed = true;
                        }
                        else if (track.FieldType == "int")
                        {
                            int value = int(key.Value.x);
                            if (PropertyGrid::Int("Value", value, -16777216, 16777216))
                                key.Value.x = float(value), changed = true;
                        }
                        else
                            curveKey(key,
                                     track.FieldType.empty() ? components : FieldWidth(track.FieldType),
                                     IsAngle(track.Path));
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Animation: {
                    auto& clip    = m_Data.Animations[s.Track].Clips[s.Item];
                    auto  seconds = [&](const char* name, double& value) {
                        float v = float(value);
                        if (PropertyGrid::Float(name, v, .01f, 0, 100, "%.3f s"))
                            value = v, changed = true;
                    };
                    if (m_Data.Animations[s.Track].Sprites)
                    {
                        if (PropertyGrid::BeginGroup("Sprite Animation"))
                        {
                            changed |= AssetCombo("Asset", AssetType::SpriteAnimation, clip.Clip);
                            changed |= PropertyGrid::InputText("Animation", clip.Movement);
                            time("Start", clip.Start);
                            time("End", clip.End);
                            seconds("Offset", clip.ClipIn);
                            float speed = float(clip.Speed);
                            if (PropertyGrid::Float("Speed", speed, .01f, .01f, 100, "%.2fx"))
                            {
                                clip.Speed = speed;
                                changed    = true;
                            }
                            changed |= PropertyGrid::Checkbox("Loop", clip.Loop);
                            PropertyGrid::EndGroup();
                        }
                        break;
                    }
                    if (PropertyGrid::BeginGroup("Timing##clip"))
                    {
                        changed |= AssetCombo("Clip", AssetType::AnimationClip, clip.Clip);
                        changed |= AssetCombo("Retarget profile", AssetType::RetargetProfile, clip.RetargetProfile);
                        time("Start", clip.Start);
                        time("End", clip.End);
                        seconds("Clip in", clip.ClipIn);
                        seconds("Clip out", clip.ClipOut);
                        float speed = float(clip.Speed);
                        if (PropertyGrid::Float("Speed", speed, .01f, .01f, 100, "%.2fx"))
                            clip.Speed = std::max(.01f, speed), changed = true;
                        if (PropertyGrid::Row("Slot"))
                        {
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            changed |= ImGui::InputTextWithHint("##slot", "Timeline", &m_Data.Animations[s.Track].Slot);
                        }
                        PropertyGrid::EndGroup();
                    }
                    if (PropertyGrid::BeginGroup("Blending"))
                    {
                        changed |= PropertyGrid::Float("Weight", clip.Weight, .01f, 0, 1, "%.2f");
                        changed |= PropertyGrid::Checkbox("Additive", clip.Additive);
                        if (clip.Additive)
                            time("Reference", clip.ReferenceTime);
                        seconds("Blend in", clip.BlendIn);
                        seconds("Blend out", clip.BlendOut);
                        PropertyGrid::EndGroup();
                    }
                    auto&                    binding = m_Data.Animations[s.Track].Binding;
                    auto                     entity  = BoundEntity(binding);
                    Ref<const SkeletonAsset> skeleton;
                    if (entity && entity.HasComponent<AnimatorComponent>())
                        skeleton = entity.GetComponent<AnimatorComponent>().SkeletonSource;
                    if (!skeleton && entity && entity.HasComponent<ModelPoseComponent>())
                        skeleton = entity.GetComponent<ModelPoseComponent>().SkeletonSource;
                    if (!skeleton && m_Assets)
                        for (auto& b : m_Data.Bindings)
                            if (b.ID == binding)
                            {
                                auto id = b.Skeleton;
                                if (entity && entity.HasComponent<AnimatorComponent>())
                                    id = entity.GetComponent<AnimatorComponent>().Skeleton;
                                if (id.IsValid())
                                    if (auto loaded = m_Assets->Request<SkeletonAsset>(id); loaded.IsReady())
                                        skeleton = loaded.Asset;
                            }
                    changed |= DrawJointMask(clip, skeleton ? skeleton.get() : nullptr);
                    break;
                }
                case RowKind::Space:
                    if (PropertyGrid::BeginGroup("Space switch"))
                    {
                        auto& key = m_Data.Spaces[s.Track].Keys[s.Item];
                        time("Transition", key.Transition);
                        PropertyGrid::BeginFree();
                        auto index = SpaceIndex(BoundEntity(m_Data.Spaces[s.Track].Binding), key.SourceID);
                        if (!index)
                            ImGui::TextColored(EditorTheme::Colors().Warning, "Missing source");
                        else if (ImGui::Button("Recompute compensation"))
                            RecordSpace(s.Track, key.Time, uint32_t(*index));
                        PropertyGrid::EndFree();
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Activation:
                    if (PropertyGrid::BeginGroup("Active range"))
                    {
                        auto& range = m_Data.Activations[s.Track].Ranges[s.Item];
                        time("Start", range.Start);
                        time("End", range.End);
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Particle:
                    if (PropertyGrid::BeginGroup("Particle section"))
                    {
                        // Start and End stay between the neighbouring sections, as a drag does; an edit the
                        // neighbours block changes nothing (no undo step).
                        using Edge          = TimelineParticleEditing::Edge;
                        const auto original = m_Data.Particles[s.Track].Sections[s.Item];
                        float      start = float(original.Start), end = float(original.End);
                        if (PropertyGrid::Float("Start", start, 0.01f, 0.0f, float(m_Data.Length), "%.3f s"))
                            changed |= TimelineParticleEditing::DragSection(
                                m_Data, s.Track, s.Item, original, Edge::Start, double(start));
                        if (PropertyGrid::Float("End", end, 0.01f, 0.0f, float(m_Data.Length), "%.3f s"))
                            changed |= TimelineParticleEditing::DragSection(m_Data,
                                                                            s.Track,
                                                                            s.Item,
                                                                            m_Data.Particles[s.Track].Sections[s.Item],
                                                                            Edge::End,
                                                                            double(end));
                        const char* onEnd[] {"Finish", "Kill"};
                        int         index = int(original.OnEnd);
                        if (PropertyGrid::Combo("On end", onEnd, 2, index))
                            changed |= TimelineParticleEditing::SetOnEnd(
                                m_Data, s.Track, s.Item, TimelineParticleOnEnd(index));
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip(
                                "Finish: stop emitting and let live particles end.\nKill: remove them at the end.");
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Events:
                    if (PropertyGrid::BeginGroup("Event"))
                    {
                        auto& e = m_Data.Events[s.Item];
                        time("Time", e.Time);
                        const auto text = [&](const char* label, std::string& value, const char* hint) {
                            if (PropertyGrid::Row(label))
                            {
                                ImGui::SetNextItemWidth(-FLT_MIN);
                                changed |= ImGui::InputTextWithHint((std::string("##") + label).c_str(), hint, &value);
                            }
                        };
                        text("Name", e.Name, "");
                        text("Payload", e.Payload, "string passed along");
                        text("Binding", e.Binding, "binding ID (optional)");
                        text("Method", e.Method, "void Method(string) on its script");
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Audio:
                    DrawAudioInspector();
                    break;
                case RowKind::Cuts:
                    if (PropertyGrid::BeginGroup("Camera cut"))
                    {
                        auto& cut = m_Data.CameraCuts[s.Item];
                        time("Start", cut.Start);
                        time("End", cut.End);
                        if (PropertyGrid::Row("Camera"))
                        {
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            if (ImGui::BeginCombo("##camera", cut.Binding.c_str()))
                            {
                                for (const auto& b : m_Data.Bindings)
                                    if (ImGui::Selectable(b.Name.c_str(), b.ID == cut.Binding))
                                        cut.Binding = b.ID, changed = true;
                                ImGui::EndCombo();
                            }
                        }
                        PropertyGrid::EndGroup();
                    }
                    break;
                default:
                    break;
            }
        if (s.Valid())
        {
            ImGui::Spacing();
            if (ImGui::Button(ICON_FA_TRASH "  Delete", {-FLT_MIN, 0}))
                DeleteSelection();
        }
        if (changed)
        {
            Changed();
            if (s.Kind == RowKind::Warp || s.Kind == RowKind::Subsequence)
            {
                auto valid = ValidateTimeline(m_Data);
                m_Status   = valid.index() ? std::get<AssetError>(valid).Message : "";
            }
        }
    }
} // namespace Kans
