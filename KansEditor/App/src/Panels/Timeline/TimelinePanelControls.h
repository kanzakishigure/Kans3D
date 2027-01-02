#pragma once
#include "TimelinePanel.h"
#include "KansEditorCore/Timeline/TimelineScriptFields.h"
#include "UI/Widgets/TimelineKeys.h"
#include <optional>

namespace Kans
{
    namespace TimelineControls
    {
        using TimelineFields::FieldChoice;
        using TimelineFields::FieldWidth;
        using TimelineKeys::SetKey;
        constexpr const char* ReadOnlyReason =
            "Stop Play to edit, key or preview. For read-only content, open an editable copy.";

        float ClampRowScroll(float scroll, size_t rows, float rowHeight, float visible);
        std::filesystem::path Canonical(const std::filesystem::path& path);
        std::string Seconds(double t);
        const std::vector<FieldChoice>& ScriptChoices(EditorAssetImportService* service);
        TimelineFields::FieldTarget
        FindField(Entity entity, const TimelinePropertyTrack& track, EditorAssetImportService* service);
        std::string PreviewValue(const TimelinePropertyTrack& track, glm::vec4 value);
        void SortKeys(TimelineCurve& curve);
        std::vector<double> KeyTimes(const TimelineTransformTrack& track);
        TimelineKey* KeyAt(TimelineCurve& curve, double time);
        bool MenuChoice(const EditorAssetChoice& choice);
        bool DraggingTimeline();
        std::optional<size_t> SpaceIndex(Entity e, UUID id);
        std::string PropertyLabel(const std::string& path);
        bool IsAngle(const std::string& path);
        void DisabledTooltip(const char* reason);
        void LockedTooltip(bool locked);

        static ImU32 Color(const ImVec4& color, float alpha = 1.0f)
        {
            return ImGui::GetColorU32(ImVec4(color.x, color.y, color.z, color.w * alpha));
        }
    } // namespace TimelineControls
} // namespace Kans
