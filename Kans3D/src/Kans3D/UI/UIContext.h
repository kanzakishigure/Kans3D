#pragma once
#include <functional>
#include <map>
#include <optional>
#include "Kans3D/Core/UUID.h"
#include "UIComponents.h"
#include "UIInput.h"
#include "UIInstance.h"
namespace Kans
{
    struct ViewUI;
    struct UITarget
    {
        std::weak_ptr<UIInstance> Instance;
        std::string               Path, Key;
        UUID                      Entity = 0;
        bool                      Screen = true;
        uint32_t LinkIndex = 0;
        std::string LinkName;
        explicit                  operator bool() const { return !Path.empty() && !Instance.expired(); }
        bool                      operator==(const UITarget& b) const
        {
            return Instance.lock() == b.Instance.lock() && Path == b.Path && Key == b.Key && Entity == b.Entity &&
                   Screen == b.Screen && LinkIndex == b.LinkIndex && LinkName == b.LinkName;
        }
        bool operator!=(const UITarget& b) const { return !(*this == b); }
    };
    enum class UIEventType
    {
        PointerEnter,
        PointerExit,
        PointerDown,
        PointerUp,
        Clicked,
        DragBegin,
        Drag,
        DragEnd,
        Scroll,
        Focused,
        Blurred,
        Changed,
        Submitted,
        Cancelled,
        LinkClicked,
        BindItem,
        Scrolled,
        SpriteEvent,
        SpriteFinished
    };
    struct UIEvent
    {
        uint64_t     Sequence = 0;
        UITarget     Target;
        UIEventType  Type;
        glm::vec2    Position {0}, Delta {0}; // Canvas pixels; scroll delta is wheel units.
        int          Button = 0;
        std::string  RowPath, RowKey;
        YAML::Node   Value; // bool, float, vec2 or UTF-8 string, depending on widget type.
        UIWidgetType WidgetType =
            UIWidgetType::Panel; // Snapshot the payload type before listeners can rebuild/remove it.
    };
    enum class UIInputDevice
    {
        KeyboardMouse,
        Gamepad
    };
    class UIContext
    {
    public:
        float SpriteTimeScale = 1;
        // projectionView uses the engine's OpenGL depth convention, before RHI conversion.
        void Process(const UIInputState&,
                     const std::vector<ViewUI>&,
                     glm::vec2         pixels,
                     const glm::mat4&  projectionView = glm::mat4(1),
                     float             seconds        = 1.f / 60,
                     const UIViewport* viewport       = nullptr);
        using InputMethodFactory = std::shared_ptr<UIInputMethod> (*)(void*, bool);
        InputMethodFactory                                                   CreateInputMethod = OpenInputMethod;
        std::shared_ptr<class UICursors>                                     Cursors;
        std::function<std::optional<Ref<const class TextureAsset>>(AssetID)> CursorPicture;
        void Process(UIInputState               input,
                     const std::vector<ViewUI>& uis,
                     const UIViewport&          viewport,
                     const glm::mat4&           projectionView = glm::mat4(1),
                     float                      seconds        = 1.f / 60)
        {
            input.PointerInside &= viewport.Contains(input.Pointer);
            input.Pointer = viewport.Map(input.Pointer);
            Process(input, uis, viewport.Pixels(), projectionView, seconds, &viewport);
        }
        const std::vector<UIEvent>& Events() const { return m_Events; } // Replaced on Process; payloads are snapshots.
        bool                        IsPointerOverUI() const { return m_PointerOverUI; }
        const UITarget&             Focus() const { return m_Focus; }
        void                        Forget(const UITarget& root);
        bool                        OpenDropdown(const UITarget&);
        bool                        IsOpen(const UITarget& t) const { return m_Popup == t; }
        void                        CloseDropdown(const UITarget& t);
        bool                        SetFocus(const UITarget&);
        bool                        SetValue(const UITarget&, const YAML::Node&, const std::string& property = {});
        using Listener = std::function<void(const UIEvent&)>;
        uint64_t Subscribe(Listener listener)
        {
            auto id = ++m_NextListener;
            m_Listeners.emplace(id, std::move(listener));
            return id;
        }
        void Unsubscribe(uint64_t id) { m_Listeners.erase(id); }
        // GLFWwindow* is intentionally opaque here. Tests can inject clipboard callbacks without GLFW.
        void SetClipboardWindow(void* window) { m_ClipboardWindow = window; }
        void SetClipboard(std::function<std::string()> read, std::function<void(const std::string&)> write)
        {
            m_ReadClipboard  = std::move(read);
            m_WriteClipboard = std::move(write);
        }
        void SetFonts(FontSystem* fonts, UIInstance::FontResolver resolver = {})
        {
            m_Fonts        = fonts;
            m_FontResolver = std::move(resolver);
        }
        float DragThreshold = 5;
        void  Reset();
        UUID          TopScreen() const { return m_Stack.empty() ? UUID(0) : m_Stack.back().ID; }
        bool          Modal() const { return !m_Stack.empty() && m_Stack.back().Modal; }
        int           Rank(UUID) const;
        UIInputDevice Device() const { return m_Device; }
        struct Entry
        {
            UUID     ID;
            bool     Modal;
            UITarget Saved;
        };
        const std::vector<Entry>& Stack() const { return m_Stack; }
        void                      Suspend();
        bool                      ConsumedNavigation = false, ConsumedSubmit = false, ConsumedBack = false;
        bool                      BlockGame = false;

    private:
        friend class Scene;
        void EndInputMethod();
        bool ProcessComposition(UIRuntimeWidget&);
        void PositionInputMethod(const ViewUI&, const UIViewport&, const glm::mat4&);
        struct Command
        {
            UUID ID;
            bool Push;
        };
        std::vector<Command>              m_Commands;
        std::vector<Entry>                m_Stack;
        std::vector<std::pair<int, UUID>> m_Additions;
        UITarget                          m_BaseFocus, m_Restore;
        std::string                       m_Initial;
        bool                              m_Close = true, m_Changed = false, m_Entering = false;
        struct DirectionState
        {
            int  Direction = 0;
            bool Engaged = false, Blocked = false, Active = false;
        };
        std::array<DirectionState, 4> m_Directions {};
        int                           m_Owner  = -1;
        double                        m_Repeat = 0;
        void                          PadInput(UIInputState&, float);
        UIInputDevice                 m_Device = UIInputDevice::KeyboardMouse;
        std::optional<glm::vec2>      m_PointerOrigin;
        std::vector<const ViewUI*>    m_Order;
        struct Hit
        {
            const ViewUI* UI;
            glm::vec2     Point;
            float         Distance;
        };
        std::vector<Hit>                        m_Hits;
        UIRuntimeWidget*             Resolve(const UITarget&) const;
        void                         Emit(const UITarget&, UIEventType, glm::vec2 position = {}, glm::vec2 delta = {});
        void                         Activate(const UITarget&);
        void                         Slider(const UITarget&, glm::vec2 position);
        void                         Scroll(const UITarget&, glm::vec2 delta, bool dragging, float seconds);
        void                         Edit(const UITarget&, const UIInputState&);
        void                         PlaceCaret(const UITarget&, glm::vec2, bool extend);
        UITarget                     Ancestor(const UITarget&, UIWidgetType) const;
        std::vector<UIEvent>         m_Events;
        UITarget                                m_Popup, m_Tip;
        glm::vec2                               m_TipPointer {};
        float                                   m_Rest = 0;
        void                                    ClosePopup();
        void                                    HideTooltip();
        UITarget                     m_Focus, m_Hover, m_Press;
        std::string                             m_PressedRow;
        glm::vec2                    m_Down {0}, m_Last {0}, m_LastCanvas {0};
        bool                         m_Dragging = false, m_PointerOverUI = false;
        uint64_t                     m_NextEvent = 0;
        std::map<uint64_t, Listener> m_Listeners;
        uint64_t                     m_NextListener = 0;
        FontSystem*                  m_Fonts        = nullptr;
        UIInstance::FontResolver     m_FontResolver;
        void*                        m_ClipboardWindow = nullptr;
        std::function<std::string()> m_ReadClipboard;
        std::function<void(const std::string&)> m_WriteClipboard;
    };
} // namespace Kans
