#include "TimelinePanel.h"
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "KansEditorCore/Timeline/TimelineTiming.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <misc/cpp/imgui_stdlib.h>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/Timeline/TimelineProperty.h"
#include "../../UI/Widgets/CurveEditor.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "TimelineFieldPreview.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/TimelineKeys.h"
#include "TimelinePanelControls.h"

namespace Kans
{
    using namespace TimelineControls;

    namespace TimelineControls
    {
        void SortKeys(TimelineCurve& curve)
        {
            std::stable_sort(
                curve.Keys.begin(), curve.Keys.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
        }

        // Key times of a transform track (its three curves keyed together or apart).
        std::vector<double> KeyTimes(const TimelineTransformTrack& track)
        {
            std::vector<double> times;
            for (const auto* curve : {&track.Position, &track.Rotation, &track.Scale})
                for (const auto& key : curve->Keys)
                    times.push_back(key.Time);
            std::sort(times.begin(), times.end());
            times.erase(std::unique(times.begin(), times.end(), [](double a, double b) { return b - a < 1e-6; }),
                        times.end());
            return times;
        }

        TimelineKey* KeyAt(TimelineCurve& curve, double time)
        {
            auto it = std::lower_bound(
                curve.Keys.begin(), curve.Keys.end(), time - 1e-6, [](auto& k, double t) { return k.Time < t; });
            return it != curve.Keys.end() && std::abs(it->Time - time) < 1e-6 ? &*it : nullptr;
        }
    } // namespace TimelineControls

    bool TimelinePanel::Undo()
    {
        if (IsReadOnly() || !m_History.Undo(m_Data))
            return false;
        SyncAutoBindings();
        m_Taps.clear();
        Single({});
        m_Drag        = DragKind::None;
        m_Dirty       = m_History.Document.Dirty();
        m_PlayerDirty = m_NeedsEvaluate = m_AudioDirty = true;
        m_AudioError.clear();
        return true;
    }

    bool TimelinePanel::Redo()
    {
        if (IsReadOnly() || !m_History.Redo(m_Data))
            return false;
        SyncAutoBindings();
        m_Taps.clear();
        Single({});
        m_Drag        = DragKind::None;
        m_Dirty       = m_History.Document.Dirty();
        m_PlayerDirty = m_NeedsEvaluate = m_AudioDirty = true;
        m_AudioError.clear();
        return true;
    }

    std::vector<TimelinePanel::Row> TimelinePanel::Rows() const
    {
        std::vector<Row> rows;
        for (size_t i = 0; i < m_Data.Patterns.size(); ++i)
            rows.push_back({RowKind::Pattern, i, {}});
        for (size_t b = 0; b < m_Data.Bindings.size(); ++b)
        {
            const auto& id = m_Data.Bindings[b].ID;
            rows.push_back({RowKind::Binding, b, id});
            for (size_t i = 0; i < m_Data.Transforms.size(); ++i)
                if (m_Data.Transforms[i].Binding == id)
                    rows.push_back({RowKind::Transform, i, id});
            for (size_t i = 0; i < m_Data.Animations.size(); ++i)
                if (m_Data.Animations[i].Binding == id)
                    rows.push_back({RowKind::Animation, i, id});
            for (size_t i = 0; i < m_Data.Spaces.size(); ++i)
                if (m_Data.Spaces[i].Binding == id)
                    rows.push_back({RowKind::Space, i, id});
            for (size_t i = 0; i < m_Data.Activations.size(); ++i)
                if (m_Data.Activations[i].Binding == id)
                    rows.push_back({RowKind::Activation, i, id});
            for (size_t i = 0; i < m_Data.Particles.size(); ++i)
                if (m_Data.Particles[i].Binding == id)
                    rows.push_back({RowKind::Particle, i, id});
            for (size_t i = 0; i < m_Data.Properties.size(); ++i)
                if (m_Data.Properties[i].Binding == id)
                    rows.push_back({RowKind::Property, i, id});
            for (size_t i = 0; i < m_Data.Audio.size(); ++i)
                if (m_Data.Audio[i].Binding == id)
                    rows.push_back({RowKind::Audio, i, id});
        }
        for (size_t i = 0; i < m_Data.Properties.size(); ++i)
            if (m_Data.Properties[i].Binding.empty())
                rows.push_back({RowKind::Property, i, {}});
        // Audio tracks bound to an entity sit under it; 2D ones after the bindings.
        for (size_t i = 0; i < m_Data.Audio.size(); ++i)
            if (m_Data.Audio[i].Binding.empty() ||
                std::none_of(m_Data.Bindings.begin(), m_Data.Bindings.end(), [&](const auto& b) {
                    return b.ID == m_Data.Audio[i].Binding;
                }))
                rows.push_back({RowKind::Audio, i, {}});
        if (m_Data.Fade)
            rows.push_back({RowKind::Fade, 0, {}});
        if (!m_Data.Warp.Keys.empty())
            rows.push_back({RowKind::Warp, 0, {}});
        std::set<uint64_t> sequenceRows;
        for (size_t i = 0; i < m_Data.Subsequences.size(); ++i)
            if (auto row = m_Data.Subsequences[i].Row; !row || sequenceRows.insert(row).second)
                rows.push_back({RowKind::Subsequence, i, {}});
        rows.push_back({RowKind::Events, 0, {}});
        rows.push_back({RowKind::Cuts, 0, {}});
        return rows;
    }

    namespace
    {
        using TimelineTiming::ItemEnd;

        using TimelineTiming::ItemTime;

        using TimelineTiming::Retime;

        bool SameItem(TimelinePanel::Selection a, TimelinePanel::Selection b)
        {
            return a.Kind == b.Kind && a.Track == b.Track &&
                   (a.Kind == TimelinePanel::RowKind::Transform ? std::abs(a.Time - b.Time) < 1e-6 : a.Item == b.Item);
        }
    } // namespace

    void TimelinePanel::Single(Selection s)
    {
        m_Items.clear();
        m_Index.clear();
        m_Tracks.clear();
        m_Selected = s;
        m_PatternKey = 0;
    }
    bool TimelinePanel::Selected(Selection s) const { return SameItem(s, m_Selected) || m_Index.count(s); }
    void TimelinePanel::Toggle(Selection s, bool toggle)
    {
        if (m_Items.empty() && m_Selected.Valid() && m_Selected.Item != SIZE_MAX && m_Selected.Kind != RowKind::Warp &&
            m_Selected.Kind != RowKind::Subsequence)
        {
            m_Index.insert(m_Selected);
            m_Items.push_back(m_Selected);
        }
        if (m_Index.insert(s).second)
            m_Items.push_back(s);
        else if (toggle)
        {
            m_Index.erase(s);
            m_Items.assign(m_Index.begin(), m_Index.end());
        }
        m_Selected = m_Items.empty() ? Selection {} : m_Items.back();
        if (m_Items.size() <= 1)
            Single(m_Selected);
        m_Tracks.clear();
    }

    void TimelinePanel::SelectRange(RowKind kind, size_t track, double from, double to)
    {
        for (auto s : ItemsOn({kind, track}))
            if (s.Time <= to && s.End >= from)
                Toggle(s, false);
    }

    std::vector<TimelinePanel::Selection> TimelinePanel::ItemsOn(TrackID id) const
    {
        auto [kind, index] = id;
        std::vector<Selection> result;
        auto                   collect = [&](const auto& list) {
            for (size_t i = 0; i < list.size(); ++i)
            {
                auto item = list[i];
                result.push_back({id.first, id.second, i, ItemTime(item), ItemEnd(item)});
            }
        };
        switch (kind)
        {
            case RowKind::Fade:
                collect(m_Data.Fade->Curve.Keys);
                break;
            case RowKind::Property:
                collect(m_Data.Properties[index].Curve.Keys);
                break;
            case RowKind::Transform:
                for (double t : KeyTimes(m_Data.Transforms[index]))
                    result.push_back({kind, index, 0, t, t});
                break;
            case RowKind::Pattern:
                collect(m_Data.Patterns[index].Clips);
                break;
            case RowKind::Audio:
                collect(m_Data.Audio[index].Clips);
                break;
            case RowKind::Animation:
                collect(m_Data.Animations[index].Clips);
                break;
            case RowKind::Particle:
                collect(m_Data.Particles[index].Sections);
                break;
            case RowKind::Activation:
                collect(m_Data.Activations[index].Ranges);
                break;
            case RowKind::Space:
                collect(m_Data.Spaces[index].Keys);
                break;
            case RowKind::Cuts:
                collect(m_Data.CameraCuts);
                break;
            case RowKind::Events:
                collect(m_Data.Events);
                break;
            default:
                break;
        }
        return result;
    }

    void TimelinePanel::SelectTrack(RowKind kind, size_t track, bool add, bool all)
    {
        if (!add)
            Single({});
        TrackID id {kind, track};
        if (all)
        {
            for (auto s : ItemsOn(id))
                Toggle(s, false);
        }
        else
        {
            m_Items.clear();
            m_Index.clear();
            m_Selected = {};
            if (!m_Tracks.insert(id).second)
                m_Tracks.erase(id);
            if ((kind == RowKind::Audio || kind == RowKind::Pattern) && m_Tracks.size() == 1 && m_Tracks.count(id))
                m_Selected = {kind, track};
        }
    }

    int TimelinePanel::PropertyWidth(const TimelinePropertyTrack& track) const
    {
        if (!track.FieldType.empty())
            return FieldWidth(track.FieldType);
        if (track.UseTimelineTime)
            return 0;
        int       width = 0;
        glm::vec4 value {};
        if (auto scene = GetScene())
            TimelineProperty(*scene, BoundEntity(track.Binding), track.Path, value, false, &width);
        return width;
    }

    double TimelinePanel::MoveDelta(double first, double last, double delta) const
    {
        return std::clamp(Snap(first + delta) - first, -first, m_Data.Length - last);
    }

    bool TimelinePanel::EditSelection(Operation op, double value)
    {
        if (IsReadOnly())
            return false;
        const bool paste = op == Operation::Paste;
        auto       items = paste ? m_Clipboard.Items : m_Items;
        if (!paste && items.empty() && m_Selected.Valid() && m_Selected.Item != SIZE_MAX)
            items.push_back(m_Selected);
        std::sort(items.begin(), items.end(), ItemLess {});
        auto                 rows = Rows();
        std::vector<TrackID> sources, targets;
        for (auto& row : rows)
        {
            TrackID id {row.Kind, row.Track};
            if (m_Tracks.count(id))
                targets.push_back(id);
            if (paste)
                continue;
            auto item = std::lower_bound(items.begin(), items.end(), Selection{row.Kind, row.Track, 0}, ItemLess{});
            if (item == items.end() || item->Kind != row.Kind || item->Track != row.Track)
                continue;
            sources.push_back(id);
            auto list = ItemsOn(id);
            for (; item != items.end() && item->Kind == row.Kind && item->Track == row.Track; ++item)
            {
                auto it = std::lower_bound(list.begin(), list.end(), *item, ItemLess {});
                if (it == list.end() || !SameItem(*item, *it))
                    return false;
                *item = *it;
            }
        }
        if (paste)
            sources = m_Clipboard.Tracks;
        if (items.empty() || sources.empty())
            return false;
        if (op == Operation::Copy)
        {
            m_Clipboard = {m_Data, items, sources, {}};
            for (auto [kind, index] : sources)
                m_Clipboard.Widths.push_back(kind == RowKind::Property ? PropertyWidth(m_Data.Properties[index]) : 0);
            return true;
        }
        if (!paste)
            targets = sources;
        auto refuse = [&](std::string reason) {
            m_Status = "Refused: " + reason;
            return false;
        };
        if (paste && targets.empty())
        {
            auto identity = [](const TimelineData& data, TrackID id) -> std::pair<std::string, std::string> {
                auto [kind, i] = id;
                switch (kind)
                {
                    case RowKind::Property:
                        return {data.Properties[i].Binding,
                                data.Properties[i].Path + "\n" + std::to_string(data.Properties[i].InstanceID)};
                    case RowKind::Transform:
                        return {data.Transforms[i].Binding, {}};
                    case RowKind::Particle:
                        return {data.Particles[i].Binding, {}};
                    case RowKind::Space:
                        return {data.Spaces[i].Binding, {}};
                    case RowKind::Activation:
                        return {data.Activations[i].Binding, {}};
                    case RowKind::Animation:
                        return {data.Animations[i].Binding, data.Animations[i].Slot};
                    case RowKind::Pattern: {
                        std::string ids;
                        for (auto& id : data.Patterns[i].Members)
                            ids += std::to_string(id.size()) + "/" + id;
                        return {ids, data.Patterns[i].Path};
                    }
                    case RowKind::Audio:
                        return {data.Audio[i].Binding, data.Audio[i].Bus};
                    default:
                        return {};
                }
            };
            for (auto source : sources)
            {
                auto                   key = identity(m_Clipboard.Data, source);
                std::optional<TrackID> match;
                for (auto& row : rows)
                {
                    TrackID candidate {row.Kind, row.Track};
                    if (row.Kind != source.first || identity(m_Data, candidate) != key)
                        continue;
                    if (match)
                        return refuse("Ambiguous track. Select a destination.");
                    match = candidate;
                }
                if (!match || std::find(targets.begin(), targets.end(), *match) != targets.end())
                    return refuse("Copied track missing. Select a destination.");
                targets.push_back(*match);
            }
        }
        if (targets.size() != sources.size())
            return refuse("Select one destination per copied track");
        auto&        src   = paste ? m_Clipboard.Data : m_Data;
        TimelineData next  = m_Data;
        double       first = items.front().Time, last = first;
        for (auto s : items)
        {
            first = std::min(first, s.Time);
            last  = std::max(last, s.End);
        }
        double factor = op == Operation::Scale ? value : 1;
        if (!(factor > 0))
            return refuse("Scale must be positive");
        double duplicate = (std::floor(last * m_Data.FrameRate + 1e-9) + 1) / m_Data.FrameRate;
        if (op == Operation::Duplicate && m_SnapEnabled && m_SnapMode != SnapMode::Frame)
        {
            if (m_Data.Tempo.empty())
                return refuse("Add a tempo marker first");
            auto nextMarker    = std::upper_bound(m_Data.Tempo.begin(),
                                                  m_Data.Tempo.end(),
                                                  last + 1e-10,
                                                  [](double time, const auto& marker) { return time < marker.Time; });
            const auto& marker = nextMarker == m_Data.Tempo.begin() ? *nextMarker : *std::prev(nextMarker);
            double      step =
                60 / marker.BPM *
                (m_SnapMode == SnapMode::Bar ? double(marker.BeatsPerBar) : 1.0 / (1 << (int(m_SnapMode) - 2)));
            duplicate = marker.Time + (std::floor((last - marker.Time) / step + 1e-9) + 1) * step;
            if (nextMarker != m_Data.Tempo.end())
                duplicate = std::min(duplicate, nextMarker->Time);
        }
        std::set<Selection, ItemLess> emitted;
        double                        offset = paste                      ? m_Time - first :
                                               op == Operation::Duplicate ? duplicate - first :
                                               op == Operation::Move      ? MoveDelta(first, last, value) :
                                                                            0;
        const bool             remove = op == Operation::Delete || op == Operation::Move || op == Operation::Scale;
        std::vector<Selection> result;
        for (size_t n = 0; n < sources.size(); ++n)
        {
            auto a = sources[n].second, b = targets[n].second;
            auto kind = sources[n].first;
            if (targets[n].first != kind ||
                std::none_of(rows.begin(), rows.end(), [&](auto& r) { return r.Kind == kind && r.Track == b; }) ||
                (kind == RowKind::Property &&
                 ((next.Properties[b].Path == "Sprite.Sprite" ? src.Properties[a].Path != "Sprite.Sprite" :
                                                                !PropertyWidth(next.Properties[b])) ||
                  (paste && (m_Clipboard.Widths[n] != PropertyWidth(next.Properties[b]) ||
                             src.Properties[a].FieldType != next.Properties[b].FieldType)))))
                return refuse("Destination track has an incompatible value type");
            auto transfer = [&](auto& input, auto& output) {
                using List = std::decay_t<decltype(output)>;
                List retained, added;
                for (size_t i = 0; i < input.size(); ++i)
                {
                    auto      item = input[i];
                    Selection key {sources[n].first, sources[n].second, i, ItemTime(item)};
                    auto      probe = key;
                    if (probe.Kind == RowKind::Transform)
                        probe.Time -= 1e-6;
                    auto hit = std::lower_bound(items.begin(), items.end(), probe, ItemLess {});
                    if (hit != items.end() && SameItem(*hit, key))
                    {
                        if (op != Operation::Delete)
                        {
                            double start = first + offset + (ItemTime(item) - first) * factor;
                            Retime(item, start, factor);
                            added.push_back(item);
                        }
                    }
                    else if (remove)
                        retained.push_back(item);
                }
                if (remove)
                    output = std::move(retained);
                if constexpr (std::is_same_v<typename List::value_type, TimelineKey>)
                {
                    auto replaced = [&](const auto& old) {
                        auto it = std::lower_bound(added.begin(),
                                                   added.end(),
                                                   old.Time - 1e-6,
                                                   [](const auto& key, double time) { return key.Time < time; });
                        return it != added.end() && std::abs(it->Time - old.Time) < 1e-6;
                    };
                    output.erase(std::remove_if(output.begin(), output.end(), replaced), output.end());
                }
                output.insert(output.end(), added.begin(), added.end());
                std::vector<size_t> order(output.size());
                for (size_t i = 0; i < order.size(); ++i)
                    order[i] = i;
                std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) {
                    return ItemTime(output[x]) < ItemTime(output[y]);
                });
                List sorted;
                for (auto i : order)
                {
                    Selection s {
                        sources[n].first, targets[n].second, sorted.size(), ItemTime(output[i]), ItemEnd(output[i])};
                    if (i >= output.size() - added.size() && (s.Kind != RowKind::Transform || emitted.insert(s).second))
                        result.push_back(s);
                    sorted.push_back(std::move(output[i]));
                }
                output = std::move(sorted);
            };
            switch (kind)
            {
                case RowKind::Fade:
                    transfer(src.Fade->Curve.Keys, next.Fade->Curve.Keys);
                    break;
                case RowKind::Property:
                    transfer(src.Properties[a].Curve.Keys, next.Properties[b].Curve.Keys);
                    break;
                case RowKind::Transform:
                    for (auto member : {&TimelineTransformTrack::Position,
                                        &TimelineTransformTrack::Rotation,
                                        &TimelineTransformTrack::Scale})
                        transfer((src.Transforms[a].*member).Keys, (next.Transforms[b].*member).Keys);
                    break;
                case RowKind::Animation:
                    transfer(src.Animations[a].Clips, next.Animations[b].Clips);
                    break;
                case RowKind::Activation:
                    transfer(src.Activations[a].Ranges, next.Activations[b].Ranges);
                    break;
                case RowKind::Particle:
                    transfer(src.Particles[a].Sections, next.Particles[b].Sections);
                    break;
                case RowKind::Space:
                    transfer(src.Spaces[a].Keys, next.Spaces[b].Keys);
                    break;
                case RowKind::Pattern:
                    transfer(src.Patterns[a].Clips, next.Patterns[b].Clips);
                    break;
                case RowKind::Audio:
                    transfer(src.Audio[a].Clips, next.Audio[b].Clips);
                    break;
                case RowKind::Events:
                    transfer(src.Events, next.Events);
                    break;
                case RowKind::Cuts:
                    transfer(src.CameraCuts, next.CameraCuts);
                    break;
                default:
                    return false;
            }
        }
        auto check = ValidateTimeline(next);
        if (check.index())
            return refuse(std::get<AssetError>(check).Message);
        m_Data = std::move(next);
        Single(result.empty() ? Selection {} : result.front());
        if (result.size() > 1)
        {
            m_Items = std::move(result);
            m_Index.insert(m_Items.begin(), m_Items.end());
        }
        m_Status.clear();
        Changed();
        m_History.Settle(m_Data, false);
        return true;
    }

    bool TimelinePanel::KeyGrid(double from, double to, int divisions)
    {
        if (IsReadOnly() || divisions < 0 || from > to || from < 0 || to > m_Data.Length)
            return false;
        auto tracks = m_Tracks;
        for (auto s : m_Items)
            tracks.emplace(s.Kind, s.Track);
        if (m_Selected.Valid())
            tracks.emplace(m_Selected.Kind, m_Selected.Track);
        if (tracks.empty() || m_Data.Tempo.empty())
        {
            m_Status = "Select curve tracks and add a tempo marker";
            return false;
        }
        for (auto id : tracks)
            if (id.first != RowKind::Transform && id.first != RowKind::Fade &&
                (id.first != RowKind::Property || id.second >= m_Data.Properties.size() ||
                 m_Data.Properties[id.second].UseTimelineTime))
            {
                m_Status = "Select transform or keyed property tracks";
                return false;
            }
        std::vector<double> ticks;
        try
        {
            ticks = TimelineGrid(m_Data.Tempo, from, to, divisions);
        }
        catch (const std::length_error& e)
        {
            m_Status = e.what();
            return false;
        }
        if (ticks.empty())
            return false;
        bool changed = false;
        auto fill    = [&](TimelineCurve& curve) {
            if (curve.Keys.empty())
                return;
            auto keys = curve.Keys;
            for (double t : ticks)
            {
                t = std::clamp(t, from, to);
                if (KeyAt(curve, t))
                    continue;
                TimelineKey key {t, curve.Sample(t)};
                auto        upper = std::upper_bound(
                    curve.Keys.begin(), curve.Keys.end(), t, [](double time, auto& k) { return time < k.Time; });
                if (curve.Keys.front().Sprite)
                {
                    if (upper == curve.Keys.begin())
                        continue;
                    key.Sprite        = std::prev(upper)->Sprite;
                    key.Interpolation = TimelineInterpolation::Constant;
                }
                else if (upper != curve.Keys.begin() && upper != curve.Keys.end())
                {
                    const auto& a     = *std::prev(upper);
                    const auto& b     = *upper;
                    key.Interpolation = a.Interpolation;
                    if (a.Interpolation == TimelineInterpolation::Bezier)
                    {
                        // Tangents are derivatives per second, unchanged at the original endpoints.
                        float dt = float(b.Time - a.Time), u = float((t - a.Time) / dt);
                        key.InTangent = key.OutTangent = (6 * u * (1 - u) / dt) * (b.Value - a.Value) +
                                                         ((1 - u) * (1 - 3 * u)) * a.OutTangent +
                                                         (u * (3 * u - 2)) * b.InTangent;
                    }
                }
                else if (upper == curve.Keys.end() &&
                         curve.Keys.back().Interpolation == TimelineInterpolation::Bezier &&
                         curve.Keys.back().OutTangent != glm::vec4(0))
                    keys[curve.Keys.size() - 1].Interpolation = TimelineInterpolation::Constant;
                keys.push_back(key);
                changed = true;
            }
            curve.Keys = std::move(keys);
            SortKeys(curve);
        };
        for (auto id : tracks)
            if (id.first == RowKind::Fade)
                fill(m_Data.Fade->Curve);
            else if (id.first == RowKind::Property)
                fill(m_Data.Properties[id.second].Curve);
            else if (id.second < m_Data.Transforms.size())
            {
                auto& track = m_Data.Transforms[id.second];
                fill(track.Position);
                fill(track.Rotation);
                fill(track.Scale);
            }
        if (!changed)
        {
            m_Status = "No new keys on populated curves";
            return false;
        }
        Single({});
        m_Tracks = tracks;
        m_Status.clear();
        Changed();
        m_History.Settle(m_Data, false);
        return true;
    }

    void TimelinePanel::SetGrid(int ruler, SnapMode mode, float zoom)
    {
        m_Ruler       = ruler;
        m_SnapEnabled = mode != SnapMode::Off;
        if (m_SnapEnabled)
            m_SnapMode = mode;
        m_Zoom = std::clamp(zoom, 10.f, 2000.f);
    }
    void TimelinePanel::TapTempo(double now)
    {
        if (IsReadOnly())
            return;
        double dt = m_Taps.empty() ? 0 : now - m_Taps.back();
        if (!m_Taps.empty() && dt < .08)
            return;
        if (dt >= 2 || (m_Taps.size() >= 2 && std::abs(dt * m_Data.Tempo.front().BPM / 60 - 1) > .25))
            m_Taps.clear();
        if (m_Taps.empty())
        {
            m_History.Settle(m_Data, false);
            m_Taps.push_back(now);
            return;
        }
        auto taps = std::move(m_Taps);
        taps.push_back(now);
        double middle = (taps.size() - 1) * .5, xy = 0, xx = 0;
        for (size_t i = 0; i < taps.size(); ++i)
        {
            double x = double(i) - middle;
            xy += x * (taps[i] - taps.front());
            xx += x * x;
        }
        double bpm = 60 * xx / xy;
        if (m_Data.Tempo.empty())
            m_Data.Tempo.emplace_back();
        m_Data.Tempo.front().BPM = taps.size() < 8 ? std::round(bpm * 10) / 10 : bpm;
        if (taps.size() == 2)
        {
            Changed();
            m_History.Settle(m_Data, false);
        }
        else
        {
            m_PlayerDirty = m_Dirty = true;
            m_History.AmendTempo(m_Data.Tempo);
        }
        m_Taps = std::move(taps);
    }

    void TimelinePanel::DrawTiming()
    {
        const char* modes[] = {"Seconds", "Frames", "Bars and beats"};
        const char* snaps[] = {"Frame", "Bar", "Beat", "Half beat", "Quarter beat"};
        int         snap    = int(m_SnapMode);
        if (PropertyGrid::BeginGroup("Time"))
        {
            PropertyGrid::Combo("Ruler", modes, 3, m_Ruler);
            if (PropertyGrid::Combo("Snap unit", snaps, 5, snap))
                m_SnapMode = SnapMode(snap);
            auto& map    = m_Data.Tempo;
            auto  marker = [&](double time) -> TempoMarker& {
                auto it = std::lower_bound(map.begin(), map.end(), time, [](auto& m, double t) { return m.Time < t; });
                if (it == map.end() || it->Time != time)
                {
                    TempoMarker m = it == map.begin() ? TempoMarker {} : *std::prev(it);
                    m.Time        = time;
                    it            = map.insert(it, m);
                    Changed();
                }
                return *it;
            };
            if (map.empty() && m_SnapMode != SnapMode::Frame && PropertyGrid::Row("No tempo marker") &&
                ImGui::Button("Add tempo marker"))
                marker(0);
            if (PropertyGrid::Row("Tempo"))
            {
                if (ImGui::Button("Tap tempo"))
                    TapTempo(ImGui::GetTime());
                ImGui::SameLine();
                ImGui::Text("%zu taps", m_Taps.size());
                if (!map.empty())
                {
                    ImGui::SameLine();
                    ImGui::Text("%.1f BPM", map.front().BPM);
                }
            }
            if (PropertyGrid::Row("Offset") && ImGui::Button("Set first beat at playhead"))
            {
                if (map.size() > 1 && m_Time >= map[1].Time)
                    m_Status = "First beat must precede the next marker";
                else
                {
                    if (map.empty())
                        map.emplace_back();
                    map.front().Time = m_Time;
                    Changed();
                }
            }
            if (PropertyGrid::Row("Changes") && ImGui::Button("Add at playhead"))
                marker(m_Time);
            PropertyGrid::EndGroup();
            for (size_t i = 0; i < map.size(); ++i)
            {
                ImGui::PushID(int(i));
                bool  erase = false;
                auto& m     = map[i];
                if (PropertyGrid::BeginGroup(("Marker " + std::to_string(i + 1)).c_str()))
                {
                    double time = m.Time, bpm = m.BPM;
                    if (PropertyGrid::Row("Time") && ImGui::InputDouble("##time", &time, 0, 0, "%.6f") &&
                        std::isfinite(time) && (!i || time > map[i - 1].Time) &&
                        (i + 1 == map.size() || time < map[i + 1].Time))
                        m.Time = time, Changed();
                    if (PropertyGrid::Row("BPM") && ImGui::InputDouble("##bpm", &bpm, 0, 0, "%.5f") && bpm > 0 &&
                        bpm <= 1e6)
                        m.BPM = bpm, Changed();
                    if (PropertyGrid::Row("Beats per bar") &&
                        ImGui::DragInt("##meter", &m.BeatsPerBar, 1, 1, 128, "%d", ImGuiSliderFlags_AlwaysClamp))
                        Changed();
                    erase = PropertyGrid::Row("") && ImGui::Button("Remove marker");
                    PropertyGrid::EndGroup();
                }
                ImGui::PopID();
                if (erase)
                {
                    map.erase(map.begin() + i);
                    Changed();
                    break;
                }
            }
        }
        if (PropertyGrid::BeginGroup("Key on grid"))
        {
            if (PropertyGrid::Row("From"))
                ImGui::InputDouble("##from", &m_From);
            if (PropertyGrid::Row("To"))
                ImGui::InputDouble("##to", &m_To);
            PropertyGrid::Combo("Interval", snaps + 1, 4, m_GridIndex);
            if (PropertyGrid::Row("") && ImGui::Button("Key selected tracks"))
                KeyGrid(m_From, m_To, (1 << m_GridIndex) >> 1);
            PropertyGrid::EndGroup();
        }
        if (!m_Status.empty())
            ImGui::TextWrapped("%s", m_Status.c_str());
    }

    namespace TimelineControls
    {
        // The property tracks whose values are radians.
        bool IsAngle(const std::string& path) { return path == "Transform.Rotation"; }
    } // namespace TimelineControls

    void TimelinePanel::DrawBatch()
    {
        if (!PropertyGrid::BeginGroup("Selection"))
            return;
        PropertyGrid::Text("Items", std::to_string(m_Items.size()), true);
        auto fields = [&](const char* label, const std::vector<TimelineKey*>& keys, int count, bool angles = false) {
            if (keys.empty() || !count || !PropertyGrid::Row(label))
                return;
            ImGui::PushID(label);
            const float unit     = angles ? glm::degrees(1.0f) : 1.0f;
            const float spacing  = EditorTheme::Px(4);
            const float field    = (ImGui::GetContentRegionAvail().x - (count - 1) * spacing) / count;
            const ImU32 colors[] = {
                IM_COL32(222, 82, 74, 255), IM_COL32(104, 186, 92, 255), IM_COL32(72, 132, 232, 255), IM_COL32_WHITE};
            for (int c = 0; c < count; ++c)
            {
                float v     = keys.front()->Value[c] * unit;
                bool  mixed = std::any_of(
                    keys.begin(), keys.end(), [&](auto k) { return k->Value[c] != keys.front()->Value[c]; });
                if (c)
                    ImGui::SameLine(0, spacing);
                ImGui::SetNextItemWidth(field);
                {
                    ImGui::PushID(c);
                    ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
                    if (ImGui::DragFloat(
                            "##value", &v, angles ? .5f : .01f, 0, 0, mixed ? "---" : angles ? "%.2f°" : "%.3f"))
                    {
                        for (auto k : keys)
                            k->Value[c] = v / unit;
                        Changed();
                    }
                    if (count > 1)
                    {
                        auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                        ImGui::GetWindowDrawList()->AddRectFilled({a.x, a.y + 3}, {a.x + 2, b.y - 3}, colors[c]);
                    }
                    if (!c && m_Layout.BatchValue.GetWidth() <= 0)
                    {
                        m_Layout.BatchValue = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                        m_Layout.MixedValue = mixed;
                    }
                    ImGui::PopItemFlag();
                    ImGui::PopID();
                }
            }
            ImGui::PopID();
        };
        std::vector<TimelineKey*> values, position, rotation, scale;
        int                       count  = 4;
        bool                      angles = true; // Every selected property key is an angle.
        std::map<size_t, int>     widths;
        for (auto s : m_Items)
            if (s.Kind == RowKind::Fade)
            {
                count  = 1;
                angles = false;
                values.push_back(&m_Data.Fade->Curve.Keys[s.Item]);
            }
            else if (s.Kind == RowKind::Property)
            {
                auto& track            = m_Data.Properties[s.Track];
                auto [entry, inserted] = widths.emplace(s.Track, 0);
                if (inserted)
                    entry->second = PropertyWidth(track);
                count  = std::min(count, entry->second);
                angles = angles && IsAngle(track.Path);
                values.push_back(&track.Curve.Keys[s.Item]);
            }
            else if (s.Kind == RowKind::Transform)
            {
                auto& track = m_Data.Transforms[s.Track];
                if (auto k = KeyAt(track.Position, s.Time))
                    position.push_back(k);
                if (auto k = KeyAt(track.Rotation, s.Time))
                    rotation.push_back(k);
                if (auto k = KeyAt(track.Scale, s.Time))
                    scale.push_back(k);
            }
        fields("Value", values, count, angles);
        for (const auto& selected : m_Items)
        {
            if (selected.Kind == RowKind::Fade)
            {
                auto& value = m_Data.Fade->Curve.Keys[selected.Item].Value.x;
                value       = std::clamp(value, 0.f, 1.f);
            }
            if (selected.Kind == RowKind::Property)
            {
                auto& track = m_Data.Properties[selected.Track];
                auto& value = track.Curve.Keys[selected.Item].Value.x;
                if (track.FieldType == "bool")
                    value = value >= .5f ? 1.f : 0.f;
                else if (track.FieldType == "int")
                    value = std::clamp(std::round(value), -16777216.f, 16777216.f);
            }
        }
        fields("Position", position, 3);
        fields("Rotation", rotation, 3, true);
        fields("Scale", scale, 3);
        PropertyGrid::Float("Scale", m_ScaleBy, .01f, .01f, 100.f, "%.3fx");
        if (PropertyGrid::Row("") && ImGui::Button("Apply scale"))
            EditSelection(Operation::Scale, m_ScaleBy);
        if (PropertyGrid::Row("Clipboard"))
        {
            if (ImGui::Button("Copy"))
                EditSelection(Operation::Copy);
            ImGui::SameLine();
            if (ImGui::Button("Duplicate"))
                EditSelection(Operation::Duplicate);
        }
        PropertyGrid::EndGroup();
    }

    double TimelinePanel::Snap(double time, bool invert) const
    {
        if (m_SnapEnabled == (invert || (m_Drag != DragKind::None && ImGui::GetIO().KeyAlt)))
            return time;
        const double fps = m_Data.FrameRate > 0 ? m_Data.FrameRate : 30;
        if (m_SnapMode == SnapMode::Frame)
            return TimelineKeys::Snap(time, fps);
        if (m_SnapMode == SnapMode::Off)
            return time;
        return SnapBeat(m_Data.Tempo, time, (1 << (int(m_SnapMode) - 1)) >> 1);
    }

    void TimelinePanel::DeleteSelection()
    {
        if (!m_Items.empty())
        {
            EditSelection(Operation::Delete);
            return;
        }
        auto& s = m_Selected;
        if (!s.Valid())
            return;
        switch (s.Kind)
        {
            case RowKind::Transform: {
                auto& track = m_Data.Transforms[s.Track];
                for (auto* curve : {&track.Position, &track.Rotation, &track.Scale})
                    curve->Keys.erase(std::remove_if(curve->Keys.begin(),
                                                     curve->Keys.end(),
                                                     [&](const auto& k) { return std::abs(k.Time - s.Time) < 1e-6; }),
                                      curve->Keys.end());
                break;
            }
            case RowKind::Warp:
                m_Data.Warp.Keys.erase(m_Data.Warp.Keys.begin() + s.Item);
                break;
            case RowKind::Subsequence:
                m_Data.Subsequences.erase(m_Data.Subsequences.begin() + s.Track);
                break;
            case RowKind::Pattern: {
                auto& clips = m_Data.Patterns[s.Track].Clips;
                if (s.Item < clips.size())
                    clips.erase(clips.begin() + s.Item);
                break;
            }
            case RowKind::Fade:
                m_Data.Fade->Curve.Keys.erase(m_Data.Fade->Curve.Keys.begin() + s.Item);
                break;
            case RowKind::Property:
                m_Data.Properties[s.Track].Curve.Keys.erase(m_Data.Properties[s.Track].Curve.Keys.begin() +
                                                            long(s.Item));
                break;
            case RowKind::Animation:
                m_Data.Animations[s.Track].Clips.erase(m_Data.Animations[s.Track].Clips.begin() + long(s.Item));
                break;
            case RowKind::Space:
                m_Data.Spaces[s.Track].Keys.erase(m_Data.Spaces[s.Track].Keys.begin() + long(s.Item));
                break;
            case RowKind::Activation:
                m_Data.Activations[s.Track].Ranges.erase(m_Data.Activations[s.Track].Ranges.begin() + long(s.Item));
                break;
            case RowKind::Particle:
                TimelineParticleEditing::DeleteSection(m_Data, s.Track, s.Item);
                break;
            case RowKind::Events:
                m_Data.Events.erase(m_Data.Events.begin() + long(s.Item));
                break;
            case RowKind::Cuts:
                m_Data.CameraCuts.erase(m_Data.CameraCuts.begin() + long(s.Item));
                break;
            case RowKind::Audio:
                if (s.Track >= m_Data.Audio.size())
                    break;
                if (s.Item < m_Data.Audio[s.Track].Clips.size())
                    m_Data.Audio[s.Track].Clips.erase(m_Data.Audio[s.Track].Clips.begin() + long(s.Item));
                else
                    m_Data.Audio.erase(m_Data.Audio.begin() + long(s.Track));
                break;
            default:
                break;
        }
        s = {};
        m_AudioError.clear();
        Changed();
    }
} // namespace Kans
