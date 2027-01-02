#pragma once
#include "WindowStyle.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>

namespace Kans::Hub
{
    constexpr ImU32 Ink = WindowStyle::Ink, Muted = WindowStyle::Muted,
                    Accent = WindowStyle::Accent, Blue = IM_COL32(47, 123, 221, 255),
                    Surface = IM_COL32(39, 39, 43, 255), Line = WindowStyle::Line,
                    Quiet = WindowStyle::Quiet, Danger = IM_COL32(255, 153, 134, 255),
                    Selected = IM_COL32(35, 57, 85, 255), Dark = IM_COL32(20, 20, 23, 255);
    namespace Style
    {
        constexpr ImU32 Canvas = WindowStyle::Canvas, Caption = IM_COL32(14, 14, 16, 255),
                        Navigation = IM_COL32(21, 21, 23, 255), Secondary = IM_COL32(202, 203, 211, 255),
                        Header = IM_COL32(48, 48, 52, 255), Placeholder = IM_COL32(39, 49, 65, 255),
                        Popup = IM_COL32(42, 42, 47, 255), Outline = IM_COL32(86, 86, 96, 255),
                        Highlight = IM_COL32(38, 71, 111, 255), Indicator = IM_COL32(69, 151, 255, 255),
                        Hover = WindowStyle::Hover, Press = IM_COL32(46, 46, 51, 255),
                        Disabled = IM_COL32(133, 134, 144, 255), White = IM_COL32_WHITE;
        constexpr ImU32 Scrim = IM_COL32(30, 30, 33, 120), Warning = IM_COL32(73, 44, 38, 255),
                        Notice = IM_COL32(48, 48, 53, 255), NoticeEdge = IM_COL32(84, 84, 92, 255);
        constexpr float Unit = 4, Gap = 8, Pad = 12, Inset = 16, Gutter = 20, Section = 24, CaptionHeight = 36,
                        CaptionWidth = 48, TabHeight = 52, Control = 36, Radius = 4, CardRadius = 7, CardEdge = 1,
                        CardHoverEdge = 2, Footer = 104, Row = 76, Thumbnail = 56, PreviewWidth = 100, PinColumn = 68,
                        SwitchWidth = 84, SortWidth = 152, OpenWidth = 152, CreateWidth = 136, FieldWidth = 248,
                        MenuWidth = 288, MenuRow = 44, VersionWidth = 200;
        constexpr float Title = WindowStyle::Title, Group = WindowStyle::Group, Name = 16, Body = WindowStyle::Body, Detail = WindowStyle::Detail, CaptionText = 12, Symbol = 20,
                        SmallSymbol = 16, ButtonSymbol = 18;
        constexpr float CoverageGamma = .67f, BoldGamma = .87f, IconContrast = 1.32f;
        constexpr float TabWidth = 116, CompactTab = 104, HeaderBreak = 920, ToolsBreak = 1000, DateBreak = 930,
                        NameColumn = PinColumn + PreviewWidth + Inset, EngineColumn = .54f, DateColumn = .71f,
                        RowActions = 164, OpenAction = 88, OpenInset = 100, RowOpenInset = 148, PinInset = 84,
                        MoreInset = 44, MetaOffset = 72, PathOffset = 28, SwitchItem = 40, SwitchPad = 2,
                        HeadingHeight = 40, ShadowSize = 20;
        constexpr float TitleY = Section + (Control - Title) / 2, ContentY = Section * 2 + Control, EngineHeight = 324,
                        DownloadHeight = 100, TrackHeight = 6;
        constexpr ImU32 Track = WindowStyle::Track, Paused = IM_COL32(150, 151, 161, 255),
                        Complete = IM_COL32(124, 213, 170, 255);
        constexpr ImU32 Remove   = IM_COL32(182, 60, 51, 255);
        constexpr ImU32 Choice = IM_COL32(34, 51, 71, 255), ChoiceEdge = IM_COL32(69, 120, 173, 255),
                        FooterBg    = IM_COL32(25, 25, 28, 255);
        constexpr float SearchInset = 32, PopupRadius = 6, CardDateSpace = 152, RowMark = 3, TabMark = 2,
                        NoticeHeight = 56, NoticeAction = 88, NoticeClose = 32, NoticeText = 48, NoticeMinimum = 380,
                        ContentPad = 32;
        inline float    PageMargin(float width)
        {
            return std::clamp(std::round((width - 1040) * .30f / Unit) * Unit, Section, 120.f);
        }
        inline ImU32     Shadow(int layer) { return IM_COL32(0, 0, 0, 10 - layer / 2); }
        constexpr double Duration = .10;

        enum class Kind
        {
            Button,
            Tab,
            Card,
            Row,
            Field,
            Menu,
            Close
        };

        struct State
        {
            bool Hovered = false, Pressed = false, Focused = false, Disabled = false;
        };

        struct Paint
        {
            ImU32 Fill, Text, Edge = 0, Mark = 0;
            float Reveal = 0;
            bool  operator==(const Paint& other) const
            {
                return Fill == other.Fill && Text == other.Text && Edge == other.Edge && Mark == other.Mark &&
                       Reveal == other.Reveal;
            }
        };

        inline Paint Colors(Kind kind, State state, ImU32 fill = Quiet, ImU32 ink = Ink, bool selected = false)
        {
            if (state.Disabled)
                return {fill ? Surface : 0,
                        Disabled,
                        kind == Kind::Card || kind == Kind::Field ? Line : 0,
                        kind == Kind::Field ? Disabled : 0};
            const bool down = state.Pressed, over = state.Hovered;
            Paint      paint {fill, ink};
            switch (kind)
            {
                case Kind::Tab:
                    paint = {down ? Quiet :
                             over ? IM_COL32(255, 255, 255, 10) :
                                    0,
                             selected || over || down ? White : Secondary,
                             0,
                             selected ? Indicator : 0};
                    break;
                case Kind::Card:
                    paint = {down ? Selected :
                             over ? IM_COL32(42, 42, 46, 255) :
                                    Surface,
                             Ink,
                             down ? Blue :
                             over ? Indicator :
                                    Line};
                    break;
                case Kind::Row:
                    paint = {down ? Highlight : over ? Selected : 0, Ink, 0, over || down ? Indicator : 0};
                    break;
                case Kind::Field:
                    paint = {down ? Navigation :
                             over ? IM_COL32(25, 25, 29, 255) :
                                    Dark,
                             down || over || state.Focused ? White : Ink,
                             down ? Indicator :
                             over ? Outline :
                                    0,
                             down || over || state.Focused ? Ink : Muted};
                    break;
                case Kind::Menu:
                    paint = {down ? Selected : over || selected ? Highlight : 0, over || selected ? White : Ink};
                    break;
                case Kind::Close:
                    paint = {down ? IM_COL32(185, 25, 40, 255) :
                             over ? WindowStyle::CloseHover :
                                    0,
                             over ? White : ink};
                    break;
                case Kind::Button:
                    if (fill == Blue)
                        paint = {down ? IM_COL32(30, 96, 181, 255) : over ? IM_COL32(61, 142, 247, 255) : Blue, White};
                    else if (fill == Remove)
                        paint = {down ? IM_COL32(147, 43, 35, 255) : over ? IM_COL32(201, 70, 60, 255) : Remove, White};
                    else if (fill == Selected)
                        paint = {down ? Selected : over ? IM_COL32(48, 88, 137, 255) : Highlight, White, Indicator};
                    else if (down || over)
                        paint = {down ? Press : Hover, White};
                    break;
            }
            if (kind == Kind::Card || kind == Kind::Row)
                paint.Reveal = over || state.Focused ? 1.f : 0.f;
            if (state.Focused && !(kind == Kind::Field && down))
                paint.Edge = Accent;
            return paint;
        }

        inline ImU32 Fade(ImU32 color, float opacity)
        {
            return (color & ~IM_COL32_A_MASK) |
                   (ImU32(std::round((color >> IM_COL32_A_SHIFT) * opacity)) << IM_COL32_A_SHIFT);
        }

        struct Transition
        {
            Paint  From {}, Target {};
            double Started = 0;
            int    Frame   = 0;

            Paint Update(Paint target, double now, int frame, bool& redraw)
            {
                if (!Frame || frame > Frame + 1)
                    From = Target = target;
                Frame = frame;
                if (!(target == Target))
                {
                    From    = Sample(now);
                    Target  = target;
                    Started = now;
                }
                if (From == Target || now >= Started + Duration)
                    return Target;
                redraw = true;
                return Sample(now);
            }

            Paint Sample(double now) const
            {
                if (From == Target || now >= Started + Duration)
                    return Target;
                const float t     = std::clamp(float((now - Started) / Duration), 0.f, 1.f);
                auto        blend = [t](ImU32 a, ImU32 b) {
                    // Weight RGB by visible coverage, then return straight alpha for ImGui.
                    const auto  x = ImGui::ColorConvertU32ToFloat4(a), y = ImGui::ColorConvertU32ToFloat4(b);
                    const float left = x.w * (1.f - t), right = y.w * t;
                    const float alpha = left + right;
                    const float weight = alpha > 0.f ? right / alpha : 0.f;
                    return ImGui::ColorConvertFloat4ToU32({x.x + (y.x - x.x) * weight,
                                                         x.y + (y.y - x.y) * weight,
                                                         x.z + (y.z - x.z) * weight,
                                                         alpha});
                };
                return {blend(From.Fill, Target.Fill),
                        blend(From.Text, Target.Text),
                        blend(From.Edge, Target.Edge),
                        blend(From.Mark, Target.Mark),
                        From.Reveal + (Target.Reveal - From.Reveal) * t};
            }
        };
    } // namespace Style
} // namespace Kans::Hub
