#include "kspch.h"
#include "UIContext.h"
#include <cmath>
#include <GLFW/glfw3.h>
#include "Kans3D/Renderer/RenderView.h"
#include "UICaret.h"
#include "UICursor.h"
#include "UINavigation.h"
namespace Kans
{
    namespace
    {
        bool      Inside(glm::vec2 p, glm::vec4 r) { return p.x >= r.x && p.y >= r.y && p.x < r.z && p.y < r.w; }
        bool      HasLinks(const UIRuntimeWidget& w)
        {
            return w.Text.Rich && !w.Text.Rich->Links.empty() && UIProperty<bool>(w.Data, "Interactable", true);
        }
        bool Selectable(const UIRuntimeWidget& w) { return w.Visible && w.Enabled && (w.Interactable || HasLinks(w)); }
        glm::vec2 Local(const UIRuntimeWidget& w, glm::vec2 p)
        {
            return glm::vec2(glm::inverse(w.Transform) * glm::vec4(p, 0, 1));
        }
        UITarget Target(const ViewUI& ui, const UIRuntimeWidget& w, const TextLink* link = nullptr)
        {
            UITarget result {ui.Instance, w.Path, w.Key, ui.EntityID, ui.Screen};
            if (link)
            {
                result.LinkIndex = link->Index;
                result.LinkName  = link->Name;
            }
            return result;
        }
    } // namespace
    static bool Center(const ViewUI&          ui,
                       const UIRuntimeWidget& w,
                       glm::vec2&             result,
                       glm::vec2              pixels,
                       const glm::mat4&       vp,
                       const TextLink*        link = nullptr)
    {
        if (!Selectable(w) || w.Size.x <= 0 || w.Size.y <= 0 || std::abs(glm::determinant(w.Transform)) < 1e-10f)
            return false;
        glm::vec2 lo = glm::max(glm::vec2(w.Bounds), glm::vec2(w.Clip));
        glm::vec2 hi = glm::min(glm::vec2(w.Bounds.z, w.Bounds.w), glm::vec2(w.Clip.z, w.Clip.w));
        if (link)
        {
            auto a = glm::max(glm::vec2(0), glm::vec2(link->Box));
            auto b = glm::min(w.Size, glm::vec2(link->Box.z, link->Box.w));
            if (a.x >= b.x || a.y >= b.y)
                return false;
            auto lower = hi, upper = lo;
            for (auto p : {a, b, glm::vec2(a.x, b.y), glm::vec2(b.x, a.y)})
            {
                auto canvas = glm::vec2(w.Transform * glm::vec4(p, 0, 1));
                lower       = glm::min(lower, canvas);
                upper       = glm::max(upper, canvas);
            }
            lo = glm::max(lo, lower);
            hi = glm::min(hi, upper);
        }
        if (!(hi.x > lo.x && hi.y > lo.y))
            return false;
        if (!ui.Screen)
        {
            auto a = lo, b = hi;
            lo = pixels;
            hi = {};
            for (auto p : {a, b, glm::vec2(a.x, b.y), glm::vec2(b.x, a.y)})
            {
                auto q = vp * ui.Transform * glm::vec4(p, 0, 1);
                if (!(q.w > 0 && std::abs(q.z) <= q.w))
                    return false;
                auto pixel = (glm::vec2(q.x, -q.y) / q.w + 1.f) * pixels * .5f;
                lo         = glm::min(lo, pixel);
                hi         = glm::max(hi, pixel);
            }
        }
        lo     = glm::max(lo, glm::vec2(0));
        hi     = glm::min(hi, pixels);
        result = (lo + hi) * .5f;
        return hi.x > lo.x && hi.y > lo.y;
    }

    std::vector<UINavigation::Choice>
    UINavigation::Collect(const std::vector<const ViewUI*>& order, glm::vec2 pixels, const glm::mat4& vp)
    {
        std::vector<Choice> choices;
        // Drawing may sort siblings independently of their authored Tab order.
        std::vector<const UIRuntimeWidget*> tree;
        auto                                visit = [&](auto&& self, const ViewUI& ui, const auto& nodes) -> void {
            auto start = tree.size();
            for (auto& item : nodes)
                tree.push_back(&item);
            std::sort(tree.begin() + start, tree.end(), [](auto a, auto b) { return a->TreeOrder < b->TreeOrder; });
            for (size_t i = start; i < start + nodes.size(); ++i)
            {
                auto      w = tree[i];
                glm::vec2 point;
                if (Center(ui, *w, point, pixels, vp))
                {
                    if (HasLinks(*w))
                    {
                        uint32_t previous = 0;
                        for (const auto& link : w->Text.Rich->Links)
                            if (previous != link.Index && Center(ui, *w, point, pixels, vp, &link))
                            {
                                choices.push_back({&ui, w, point, &link});
                                previous = link.Index;
                            }
                    }
                    else
                        choices.push_back({&ui, w, point});
                }
                self(self, ui, w->Children);
            }
            tree.resize(start);
        };
        for (auto ui : order)
            visit(visit, *ui, ui->Instance->Widgets());
        return choices;
    }
    const UINavigation::Choice* UINavigation::Destination(const std::vector<Choice>& choices,
                                                          const UIRuntimeWidget&     widget,
                                                          glm::vec2                  originCenter,
                                                          glm::vec2                  axis)
    {
        const auto*   w  = &widget;
        bool          up = axis.y < 0, down = axis.y > 0, left = axis.x < 0;
        auto          name = UIProperty<std::string>(w->Data,
                                                     up   ? "NavUp" :
                                                     down ? "NavDown" :
                                                     left ? "NavLeft" :
                                                            "NavRight",
                                                     "");
        float         best = std::numeric_limits<float>::infinity();
        const Choice* next = nullptr;
        for (auto& item : choices)
        {
            if (item.Widget == w)
                continue;
            if (!name.empty() && item.Widget->Path == name && item.Surface->Instance->Find(w->Path) == w)
            {
                next = &item;
                break;
            }
            auto  delta = item.Center - originCenter;
            float score = glm::dot(delta, delta);
            if (glm::dot(delta, axis) > .001f && score < best)
            {
                best = score;
                next = &item;
            }
        }
        return next;
    }
    UIRuntimeWidget* UIContext::Resolve(const UITarget& t) const
    {
        auto i = t.Instance.lock();
        auto w = i ? i->MutableFind(t.Path) : nullptr;
        return w && w->Key == t.Key ? w : nullptr;
    }
    void UIContext::Emit(const UITarget& t, UIEventType type, glm::vec2 p, glm::vec2 delta)
    {
        if (!t)
            return;
        UIEvent e {++m_NextEvent, t, type, p, delta};
        if (auto i = t.Instance.lock())
        {
            e.Value = type == UIEventType::LinkClicked ? YAML::Node(t.LinkName) : i->Value(t.Path);
            if (auto w = i->Find(t.Path))
                e.WidgetType = w->Data.Type;
        }
        m_Events.push_back(std::move(e));
    }
    void UIContext::Suspend()
    {
        EndInputMethod();
        Cursors.reset();
        m_Press = m_Hover = {};
        m_Dragging = m_PointerOverUI = false;
        m_Owner                      = -1;
        m_Repeat                     = 0;
        m_Directions                 = {};
        m_PointerOrigin.reset();
    }

    void UIContext::PadInput(UIInputState& input, float seconds)
    {
        bool keyboard = !input.KeyDown.empty() || !input.Typed.empty();
        bool mouse    = input.Scroll != glm::vec2(0) ||
                        std::any_of(input.ButtonDown.begin(), input.ButtonDown.end(), [](bool value) { return value; });
        if (!m_PointerOrigin)
            m_PointerOrigin = input.Pointer;
        if (glm::length(input.Pointer - *m_PointerOrigin) >= 3)
        {
            m_PointerOrigin = input.Pointer;
            mouse           = true;
        }
        int winner = -1, move = 0;
        for (int slot = 0; slot < 4; ++slot)
        {
            auto&       state     = m_Directions[slot];
            const auto& pad       = input.Pads[slot];
            auto        v         = pad.Left;
            float       magnitude = glm::max(std::abs(v.x), std::abs(v.y));
            state.Engaged         = magnitude >= (state.Engaged ? .35f : .55f);
            bool active           = state.Engaged || glm::max(std::abs(pad.Right.x), std::abs(pad.Right.y)) >= .55f ||
                                    glm::max(pad.Triggers.x, pad.Triggers.y) >= .55f;
            if (!input.Baseline && (pad.Down || pad.Up || (active && !state.Active)))
                m_Device = UIInputDevice::Gamepad;
            state.Active  = active;
            int bits      = (pad.Buttons | pad.Down) >> 11;
            int x         = int(bool(bits & 2)) - int(bool(bits & 8));
            int y         = int(bool(bits & 1)) - int(bool(bits & 4));
            int direction = bits                           ? (y ? (y > 0 ? 1 : 3) :
                                                              x ? (x > 0 ? 2 : 4) :
                                                                  0) :
                            !state.Engaged                 ? 0 :
                            std::abs(v.y) >= std::abs(v.x) ? (v.y > 0 ? 1 : 3) :
                                                             (v.x > 0 ? 2 : 4);
            state.Blocked = direction && (input.Baseline || state.Blocked);
            if (state.Blocked)
                direction = 0;
            bool fresh      = direction && state.Direction != direction;
            state.Direction = direction;
            if (winner < 0 && (fresh || (pad.Down & 3)))
            {
                winner = slot;
                move   = fresh ? direction : 0;
            }
        }
        if (keyboard || mouse)
            m_Device = UIInputDevice::KeyboardMouse;
        if (winner >= 0)
        {
            m_Owner  = winner;
            m_Repeat = .40;
            if (!keyboard)
            {
                input.Submit |= bool(input.Pads[winner].Down & 1);
                input.Cancel |= bool(input.Pads[winner].Down & 2);
            }
        }
        else if (m_Owner >= 0)
        {
            int direction = m_Directions[m_Owner].Direction;
            if (!direction)
                m_Owner = -1;
            else if ((m_Repeat -= seconds) <= 1e-7)
            {
                move     = direction;
                m_Repeat = m_Repeat <= -.1 ? .1 : m_Repeat + .1;
            }
        }
        if (!keyboard)
        {
            input.Up |= move == 1;
            input.Right |= move == 2;
            input.Down |= move == 3;
            input.Left |= move == 4;
        }
    }

    void UIContext::Reset()
    {
        Suspend();
        m_Device = UIInputDevice::KeyboardMouse;
        m_Commands.clear();
        m_Stack.clear();
        m_BaseFocus = m_Restore = {};
        m_Initial.clear();
        m_Changed = m_Entering = BlockGame = false;
        m_Focus                            = {};
        m_Hover                            = {};
        m_Press                            = {};
        m_Events.clear();
        m_Dragging      = false;
        m_PointerOverUI = false;
    }
    bool UIContext::SetFocus(const UITarget& t)
    {
        if (t)
        {
            auto w = Resolve(t);
            if (!w || !Selectable(*w) || (!m_Stack.empty() && (!t.Screen || t.Entity != TopScreen())))
                return false;
        }
        if (t == m_Focus)
        {
            if (auto current = Resolve(t); current && !current->Editing)
            {
                current->EditOriginal = UIProperty<std::string>(current->Data, "Text", "");
                current->Editing      = true;
            }
            return true;
        }
        EndInputMethod();
        if (auto old = Resolve(m_Focus))
            old->Editing = false;
        Emit(m_Focus, UIEventType::Blurred);
        m_Focus = t;
        if (auto w = Resolve(t))
        {
            w->EditOriginal = UIProperty<std::string>(w->Data, "Text", "");
            w->Editing      = true;
            w->CaretTime    = 0;
        }
        Emit(t, UIEventType::Focused);
        return true;
    }
    bool UIContext::SetValue(const UITarget& t, const YAML::Node& value)
    {
        auto i = t.Instance.lock();
        auto w = Resolve(t);
        if (!i || !w)
            return false;
        std::vector<std::pair<UITarget, std::string>>            before;
        std::function<void(const std::vector<UIRuntimeWidget>&)> visit = [&](auto& nodes) {
            for (auto& c : nodes)
            {
                auto target = t;
                target.Path = c.Path;
                target.Key  = c.Key;
                if (c.Path == t.Path || c.Data.Type == UIWidgetType::Toggle)
                    before.push_back({target, YAML::Dump(i->Value(c.Path))});
                visit(c.Children);
            }
        };
        visit(i->Widgets());
        if (!i->SetValue(t.Path, value))
            return false;
        for (auto& [target, old] : before)
            if (old != YAML::Dump(i->Value(target.Path)))
                Emit(target, UIEventType::Changed);
        return true;
    }
    void UIContext::Activate(const UITarget& t)
    {
        auto w = Resolve(t);
        if (!w || !Selectable(*w))
            return;
        if (t.LinkIndex)
        {
            if (HasLinks(*w))
                for (const auto& link : w->Text.Rich->Links)
                    if (link.Index == t.LinkIndex && link.Name == t.LinkName)
                    {
                        Emit(t, UIEventType::LinkClicked);
                        break;
                    }
            return;
        }
        Emit(t, UIEventType::Clicked, glm::vec2(w->Transform * glm::vec4(w->Size * .5f, 0, 1)));
        if (w->Data.Type == UIWidgetType::Toggle)
        {
            bool grouped = !UIProperty<std::string>(w->Data, "Group", "").empty();
            SetValue(t, YAML::Node(grouped || !UIProperty<bool>(w->Data, "IsOn", false)));
        }
    }
    UITarget UIContext::Ancestor(const UITarget& t, UIWidgetType type) const
    {
        auto out = t;
        auto i   = t.Instance.lock();
        if (!i)
            return {};
        while (true)
        {
            auto w = i->Find(out.Path);
            if (w && w->Data.Type == type)
            {
                out.Key = w->Key;
                return out;
            }
            auto slash = out.Path.find_last_of('/');
            if (slash == std::string::npos)
                return {};
            out.Path.resize(slash);
        }
    }
    void UIContext::Slider(const UITarget& t, glm::vec2 p)
    {
        auto w = Resolve(t);
        if (!w || w->Data.Type != UIWidgetType::Slider)
            return;
        auto  local    = Local(*w, p);
        auto  dir      = UIProperty<std::string>(w->Data, "Direction", "LeftToRight");
        int   axis     = dir == "BottomToTop" || dir == "TopToBottom" ? 1 : 0;
        float fraction = w->Size[axis] > 0 ? local[axis] / w->Size[axis] : 0;
        if (dir == "RightToLeft" || dir == "BottomToTop")
            fraction = 1 - fraction;
        float min = UIProperty<float>(w->Data, "Min", 0), max = UIProperty<float>(w->Data, "Max", 1);
        SetValue(t, YAML::Node(min + fraction * (max - min)));
    }
    void UIContext::Scroll(const UITarget& t, glm::vec2 delta, bool dragging, float seconds)
    {
        auto w = Resolve(t);
        if (!w)
            return;
        auto i       = t.Instance.lock();
        auto name    = UIProperty<std::string>(w->Data, "Content", "Content");
        auto content = i->Find(w->Path + '/' + name);
        if (!content)
            content = i->Find(name);
        if (!content)
            return;
        auto viewportPath = UIProperty<std::string>(w->Data, "Viewport", "");
        auto viewport     = viewportPath.empty() ? nullptr : i->Find(w->Path + '/' + viewportPath);
        if (!viewport && !viewportPath.empty())
            viewport = i->Find(viewportPath);
        auto extent = glm::max(glm::vec2(1), content->Size - (viewport ? viewport->Size : w->Size));
        auto d      = -delta * (dragging ? 1.f : UIProperty<float>(w->Data, "WheelSpeed", 30)) / extent;
        if (!UIProperty<bool>(w->Data, "Horizontal", false))
            d.x = 0;
        if (!UIProperty<bool>(w->Data, "Vertical", true))
            d.y = 0;
        auto next = UIVec2(w->Data.Properties["ScrollPosition"]) + d;
        if (dragging && UIProperty<std::string>(w->Data, "Movement", "Clamped") == "Elastic")
            w->ElasticOffset += (glm::clamp(next, glm::vec2(0), glm::vec2(1)) - next) * extent * .4f;
        SetValue(t, UIEncode(next));
        if (dragging && UIProperty<bool>(w->Data, "Inertia", false) && seconds > 0)
            w->ScrollVelocity = d / seconds;
    }
    void UIContext::PlaceCaret(const UITarget& t, glm::vec2 p, bool extend)
    {
        auto w = Resolve(t);
        if (!w || w->Data.Type != UIWidgetType::InputField)
            return;
        if (w->Composition && w->Composition->Active)
            return;
        UIPlaceCaret(*w, Local(*w, p) + w->TextScroll);
        if (!extend)
            w->Anchor = w->Caret;
        w->CaretTime = 0;
    }
    void UIContext::Process(const UIInputState&        source,
                            const std::vector<ViewUI>& uis,
                            glm::vec2                  pixels,
                            const glm::mat4&           vp,
                            float                      seconds,
                            const UIViewport*          viewport)
    {
        m_Events.clear();
        if (auto field = Resolve(m_Focus);
            field && field->Composition && (!viewport || field->Composition->Window != viewport->Window))
            EndInputMethod();
        ConsumedNavigation = ConsumedSubmit = ConsumedBack = false;
        // Avoid copying the keyboard sets on idle frames. Pad intents are the only
        // synthesized input and are local to this dispatch.
        std::optional<UIInputState> mapped;
        const bool                  padUse = std::any_of(source.Pads.begin(), source.Pads.end(), [](const UIPad& pad) {
            return pad.Down || pad.Up || pad.Buttons || pad.Left != glm::vec2(0) || pad.Right != glm::vec2(0) ||
                   pad.Triggers != glm::vec2(0);
        });
        if (source.Baseline || m_Changed)
            Suspend();
        if (!source.GameFocused)
        {
            Suspend();
            mapped.emplace();
            mapped->PointerInside = false;
            mapped->GameFocused   = false;
        }
        else if (padUse || m_Changed || m_Owner >= 0 || !m_PointerOrigin || source.Pointer != *m_PointerOrigin ||
                 !source.KeyDown.empty() || !source.Typed.empty() || source.Scroll != glm::vec2(0) ||
                 std::any_of(source.ButtonDown.begin(), source.ButtonDown.end(), [](bool b) { return b; }) ||
                 std::any_of(m_Directions.begin(), m_Directions.end(), [](const DirectionState& state) {
                     return state.Active || state.Blocked || state.Direction;
                 }))
        {
            mapped.emplace(source);
            if (m_Changed)
            {
                mapped->ButtonDown.fill(false);
                mapped->ButtonUp.fill(false);
                mapped->Scroll = {};
                m_Changed      = false;
            }
            PadInput(*mapped, seconds);
        }
        const auto& input = mapped ? *mapped : source;
        auto&       order = m_Order;
        order.clear();
        for (auto& ui : uis)
        {
            if (ui.Instance)
            {
                ui.Instance->SetGamepadPrompts(m_Device == UIInputDevice::Gamepad);
                const bool closing = ui.Instance->Closing();
                ui.Instance->AdvanceAnimations(seconds);
                if (closing)
                    continue;
            }
            if (!m_Stack.empty() && (!ui.Screen || ui.EntityID != TopScreen()))
                continue;
            if (!ui.Instance || !ui.Instance->Data())
                continue;
            ui.Instance->Update(ui.Screen ? pixels : ui.Instance->Data()->ReferenceResolution, m_Fonts, m_FontResolver);
            order.push_back(&ui);
        }
        auto live = [&](const UITarget& t) {
            auto w = Resolve(t);
            if (!w || !Selectable(*w))
                return false;
            return std::any_of(order.begin(), order.end(), [&](auto ui) {
                return ui->Instance == t.Instance.lock() && ui->Screen == t.Screen && ui->EntityID == t.Entity;
            });
        };
        if (m_Focus && !live(m_Focus))
            SetFocus({});
        if (m_Press && !live(m_Press))
        {
            if (m_Dragging)
                Emit(m_Press, UIEventType::DragEnd);
            m_Press    = {};
            m_Dragging = false;
        }
        auto      inverse = glm::inverse(vp);
        glm::vec2 ndc     = pixels.x > 0 && pixels.y > 0 ?
                                glm::vec2(2 * input.Pointer.x / pixels.x - 1, 1 - 2 * input.Pointer.y / pixels.y) :
                                glm::vec2(0);
        auto      near4 = inverse * glm::vec4(ndc, -1, 1), far4 = inverse * glm::vec4(ndc, 1, 1);
        glm::vec3 origin = glm::vec3(near4) / near4.w, ray = glm::normalize(glm::vec3(far4) / far4.w - origin);
        auto      point = [&](const ViewUI& ui, glm::vec2& p, float& distance) {
            if (ui.Screen)
            {
                p        = input.Pointer;
                distance = 0;
                return true;
            }
            if (std::abs(glm::determinant(ui.Transform)) < 1e-10f)
                return false;
            auto inv = glm::inverse(ui.Transform);
            auto o = glm::vec3(inv * glm::vec4(origin, 1)), d = glm::vec3(inv * glm::vec4(ray, 0));
            if (std::abs(d.z) < 1e-8f || (!ui.DoubleSided && d.z > 0))
                return false;
            distance = -o.z / d.z;
            if (distance < 0 || !std::isfinite(distance))
                return false;
            p = glm::vec2(o + d * distance);
            return true;
        };
        auto& candidates = m_Hits;
        candidates.clear();
        if (input.PointerInside)
            for (auto ui : order)
            {
                glm::vec2 p;
                float     d;
                if (point(*ui, p, d))
                    candidates.push_back({ui, p, d});
            }
        std::sort(candidates.begin(), candidates.end(), [](auto& a, auto& b) {
            if (a.UI->Screen != b.UI->Screen)
                return a.UI->Screen;
            if (!a.UI->Screen && a.Distance != b.Distance)
                return a.Distance < b.Distance;
            if (a.UI->SortOrder != b.UI->SortOrder)
                return a.UI->SortOrder > b.UI->SortOrder;
            return a.UI->EntityID > b.UI->EntityID;
        });
        UITarget  hit;
        glm::vec2 hitPoint = input.Pointer;
        bool      blocked  = false;
        const UIRuntimeWidget* cursor   = nullptr;
        for (auto& c : candidates)
        {
            auto find = [&](auto&& self, const auto& nodes, const UIRuntimeWidget* inherited) -> bool {
                for (auto it = nodes.rbegin(); it != nodes.rend(); ++it)
                {
                    auto& w = *it;
                    if (!w.Visible || !w.Enabled)
                        continue;
                    const auto* shape = w.CursorTexture.IsValid() ? &w : inherited;
                    if (self(self, w.Children, shape))
                        return true;
                    if (std::abs(glm::determinant(w.Transform)) < 1e-10f || !Inside(c.Point, w.Clip) ||
                        !Inside(Local(w, c.Point), {0, 0, w.Size.x, w.Size.y}))
                        continue;
                    if (!cursor)
                        cursor = shape;
                    if (w.Data.Type == UIWidgetType::BackgroundBlur)
                        continue;
                    if (HasLinks(w))
                    {
                        auto point = Local(w, c.Point);
                        for (const auto& link : w.Text.Rich->Links)
                            if (Inside(point, link.Box))
                            {
                                hit = Target(*c.UI, w, &link);
                                return true;
                            }
                        continue;
                    }
                    if (Selectable(w))
                    {
                        hit = Target(*c.UI, w);
                        return true;
                    }
                    if (UIProperty<bool>(w.Data, "BlockPointer", false))
                    {
                        blocked = true;
                        return true;
                    }
                }
                return false;
            };
            if (find(find, c.UI->Instance->Widgets(), nullptr))
            {
                hitPoint = c.Point;
                break;
            }
        }
        m_PointerOverUI    = bool(hit) || blocked;
        if (viewport && viewport->Window && input.GameFocused && input.PointerInside && CursorPicture)
        {
            if (cursor && !Cursors)
                Cursors = std::make_shared<UICursors>();
            if (Cursors)
            {
                auto id      = cursor ? cursor->CursorTexture : AssetID {};
                auto picture = cursor ? CursorPicture(id) : std::nullopt;
                Cursors->Show(viewport->Window,
                              picture ? id : AssetID {},
                              picture.value_or(nullptr),
                              cursor ? UIVec2(cursor->Data.Properties["CursorHotspot"]) : glm::vec2(0));
            }
        }
        auto capturedPoint = [&](const UITarget& target) {
            for (auto ui : order)
                if (ui->Instance == target.Instance.lock() && ui->Screen == target.Screen &&
                    ui->EntityID == target.Entity)
                {
                    glm::vec2 p;
                    float     distance;
                    if (point(*ui, p, distance))
                        return p;
                }
            return input.Pointer;
        };
        if (hit != m_Hover)
        {
            Emit(m_Hover, UIEventType::PointerExit, capturedPoint(m_Hover));
            m_Hover = hit;
            Emit(hit, UIEventType::PointerEnter, hitPoint);
        }
        bool clicked = false;
        if (input.ButtonDown[0])
        {
            m_Press = hit;
            m_Down = m_Last = input.Pointer;
            m_LastCanvas    = hitPoint;
            m_Dragging      = false;
            SetFocus(hit);
            Emit(hit, UIEventType::PointerDown, hitPoint);
            Slider(hit, hitPoint);
            PlaceCaret(hit, hitPoint, input.Shift);
            if (auto scroll = Resolve(Ancestor(hit, UIWidgetType::ScrollView)))
                scroll->ScrollVelocity = {};
        }
        if (m_Press)
        {
            auto p = capturedPoint(m_Press);
            if (!m_Dragging && glm::length(input.Pointer - m_Down) > DragThreshold)
            {
                m_Dragging = true;
                Emit(m_Press, UIEventType::DragBegin, p);
            }
            if (m_Dragging && input.Pointer != m_Last)
            {
                auto delta = p - m_LastCanvas;
                Emit(m_Press, UIEventType::Drag, p, delta);
                Slider(m_Press, p);
                PlaceCaret(m_Press, p, true);
                Scroll(Ancestor(m_Press, UIWidgetType::ScrollView), delta, true, seconds);
            }
            m_LastCanvas = p;
            if (input.ButtonUp[0])
            {
                Emit(m_Press, UIEventType::PointerUp, p);
                if (m_Dragging)
                    Emit(m_Press, UIEventType::DragEnd, p);
                else if (hit == m_Press)
                {
                    auto firstEvent = m_Events.size();
                    clicked         = true;
                    Activate(hit);
                    for (size_t event = firstEvent; event < m_Events.size(); ++event)
                        if (m_Events[event].Type == UIEventType::Clicked)
                            m_Events[event].Position = hitPoint;
                }
                m_Press    = {};
                m_Dragging = false;
            }
        }
        m_Last = input.Pointer;
        if (input.Scroll != glm::vec2(0) && !blocked)
        {
            auto scroll = Ancestor(hit, UIWidgetType::ScrollView);
            Emit(scroll, UIEventType::Scroll, hitPoint, input.Scroll);
            Scroll(scroll, input.Scroll, false, seconds);
        }
        auto      key = [&](KeyCode k) { return input.KeyDown.count(k) != 0; };
        bool      up = input.Up || key(KeyCode::Up), down = input.Down || key(KeyCode::Down),
                  left = input.Left || key(KeyCode::Left), right = input.Right || key(KeyCode::Right);
        bool      tab = key(KeyCode::Tab), submit = input.Submit || key(KeyCode::Enter) || key(KeyCode::KPEnter);
        bool      cancel    = input.Cancel || key(KeyCode::Escape);
        bool      direction = up || down || left || right;
        glm::vec2 originCenter {};
        auto      eligible = [&](const UITarget& t) {
            auto widget = Resolve(t);
            return widget && std::any_of(order.begin(), order.end(), [&](const ViewUI* ui) {
                       if (ui->EntityID != t.Entity || ui->Screen != t.Screen || ui->Instance != t.Instance.lock())
                           return false;
                       if (!t.LinkIndex)
                           return Center(*ui, *widget, originCenter, pixels, vp);
                       if (HasLinks(*widget))
                           for (const auto& link : widget->Text.Rich->Links)
                               if (link.Index == t.LinkIndex && link.Name == t.LinkName &&
                                   Center(*ui, *widget, originCenter, pixels, vp, &link))
                                   return true;
                       return false;
                   });
        };
        if (m_Focus && !eligible(m_Focus))
            SetFocus({});
        bool hadFocus = bool(m_Focus);
        if (m_Entering && eligible(m_Restore) && !input.ButtonDown[0])
            SetFocus(m_Restore);
        using UINavigation::Choice;
        std::vector<Choice> choices;
        if (m_Entering || tab || direction || (submit && !m_Focus))
            choices = UINavigation::Collect(order, pixels, vp);
        auto choose  = [&](const Choice& choice) { SetFocus(Target(*choice.Surface, *choice.Widget, choice.Link)); };
        auto initial = [&] {
            auto at = std::find_if(
                choices.begin(), choices.end(), [&](const Choice& item) { return item.Widget->Path == m_Initial; });
            if (!choices.empty())
                choose(at == choices.end() ? choices.front() : *at);
        };
        if (m_Entering)
        {
            if (!m_Focus && !m_Stack.empty())
                initial();
            m_Entering = !m_Stack.empty() && !m_Focus;
        }
        auto w             = Resolve(m_Focus);
        bool field         = w && w->Data.Type == UIWidgetType::InputField;
        bool padDirection  = input.Up || input.Down || input.Left || input.Right;
        ConsumedNavigation = !choices.empty() && (direction || tab);
        ConsumedSubmit     = submit && (w || !choices.empty());
        ConsumedBack       = cancel && (w || !m_Stack.empty());
        auto adjust        = [&]() {
            if (!w || w->Data.Type != UIWidgetType::Slider)
                return false;
            auto  dir      = UIProperty<std::string>(w->Data, "Direction", "LeftToRight");
            bool  vertical = dir == "BottomToTop" || dir == "TopToBottom";
            bool  reverse  = dir == "RightToLeft" || dir == "BottomToTop";
            float sign     = vertical ? (down ? 1.f : up ? -1.f : 0.f) : (right ? 1.f : left ? -1.f : 0.f);
            if (sign == 0)
                return false;
            if (reverse)
                sign = -sign;
            float step = UIProperty<float>(
                w->Data,
                "Step",
                UIProperty<bool>(w->Data, "WholeNumbers", false) ?
                    1.f :
                    (UIProperty<float>(w->Data, "Max", 1) - UIProperty<float>(w->Data, "Min", 0)) / 10);
            SetValue(m_Focus, YAML::Node(UIProperty<float>(w->Data, "Value", 0) + sign * step));
            return true;
        };
        if (field && w->Composition && ProcessComposition(*w))
        {
            ConsumedNavigation |= direction || tab;
            ConsumedSubmit |= submit;
            ConsumedBack |= cancel;
        }
        else if (!cancel && !hadFocus && w && (direction || submit || tab))
        {
            // Initial focus already consumed this step.
        }
        else if (cancel)
        {
            if (m_Focus.LinkIndex)
                SetFocus({});
            else if (field && w->Editing)
            {
                UIInputState escape;
                escape.Cancel = true;
                Edit(m_Focus, escape);
                w->Editing = false;
            }
            else
            {
                Emit(m_Focus, UIEventType::Cancelled);
                if (!m_Stack.empty() && m_Close)
                    m_Commands.push_back({TopScreen(), false});
            }
        }
        else if (tab && !choices.empty())
        {
            auto at    = std::find_if(choices.begin(), choices.end(), [&](const Choice& c) {
                return c.Widget == w && (!c.Link || c.Link->Index == m_Focus.LinkIndex);
            });
            int  count = int(choices.size());
            int  index = at == choices.end() ? (input.Shift ? 0 : -1) : int(at - choices.begin());
            choose(choices[(index + (input.Shift ? -1 : 1) + count) % count]);
        }
        else if (!w && (direction || submit))
            initial();
        else if (field && !padDirection)
        {
            if (w->Editing || submit || !input.Typed.empty())
            {
                SetFocus(m_Focus);
                Edit(m_Focus, input);
            }
        }
        else if (w && direction && !adjust())
        {
            glm::vec2 axis = up ? glm::vec2(0, -1) : down ? glm::vec2(0, 1) : left ? glm::vec2(-1, 0) : glm::vec2(1, 0);
            auto      next = UINavigation::Destination(choices, *w, originCenter, axis);
            if (next)
                choose(*next);
        }
        else if (submit && !direction && !clicked)
            Activate(m_Focus);
        for (auto ui : order)
        {
            static const std::string empty;
            auto                     same = [&](const UITarget& t) -> const std::string& {
                return t.Instance.lock() == ui->Instance && t.Entity == ui->EntityID && t.Screen == ui->Screen ?
                           t.Path :
                           empty;
            };
            std::vector<std::pair<UITarget, std::string>> scrolling;
            auto                                          remember = [&](auto&& self, const auto& nodes) -> void {
                for (auto& widget : nodes)
                {
                    if (widget.Data.Type == UIWidgetType::ScrollView && glm::length(widget.ScrollVelocity) > .01f)
                        scrolling.push_back({Target(*ui, widget), YAML::Dump(ui->Instance->Value(widget.Path))});
                    self(self, widget.Children);
                }
            };
            remember(remember, ui->Instance->Widgets());
            ui->Instance->UpdateInteraction(seconds, same(m_Hover), same(m_Press), same(m_Focus), false, nullptr);
            for (auto& [target, before] : scrolling)
                if (before != YAML::Dump(ui->Instance->Value(target.Path)))
                    Emit(target, UIEventType::Changed);
            ui->Instance->Update(
                ui->Screen ? pixels : ui->Instance->Data()->ReferenceResolution, m_Fonts, m_FontResolver);
            if (input.GameFocused && viewport && viewport->Window && ui->Instance == m_Focus.Instance.lock())
                PositionInputMethod(*ui, *viewport, vp);
        }
        // Callbacks run after traversal; they may mutate trees or unsubscribe safely.
        if (m_Listeners.empty() || m_Events.empty())
            return;
        auto events    = m_Events;
        auto listeners = m_Listeners;
        for (auto& e : events)
            for (auto& [id, listener] : listeners)
                if (m_Listeners.count(id))
                    listener(e);
    }
} // namespace Kans
