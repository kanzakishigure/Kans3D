#include "kspch.h"
#include "UIInput.h"
#ifdef _WIN32
#include <commctrl.h>
#include <imm.h>
#include "Kans3D/Platform/Windows/Win32InputMethod.h"
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#endif

namespace Kans
{
    std::u32string UIFromUTF16(std::u16string_view text)
    {
        std::u32string result;
        for (size_t i = 0; i < text.size(); ++i)
        {
            char32_t c = text[i];
            if (c >= 0xd800 && c <= 0xdbff && i + 1 < text.size() && text[i + 1] >= 0xdc00 && text[i + 1] <= 0xdfff)
                c = 0x10000 + ((c - 0xd800) << 10) + (text[++i] - 0xdc00);
            if (c < 0xd800 || c > 0xdfff)
                result += c;
        }
        return result;
    }

#ifdef _WIN32
    namespace
    {
        struct InputContext
        {
            HWND Handle;
            HIMC Value = ImmGetContext(Handle);
            ~InputContext()
            {
                if (Value)
                    ImmReleaseContext(Handle, Value);
            }
        };

        struct WindowsInputMethod final : UIInputMethod
        {
            HWND Handle  = nullptr;
            bool Desktop = false, Started = false;
            using Kind = UICompositionEvent::Kind;

            ~WindowsInputMethod() override
            {
                if (!Handle)
                    return;
                if (GetPropW(Handle, Win32InputMethod::GameField) == this)
                {
                    RemovePropW(Handle, Win32InputMethod::GameField);
                    Win32InputMethod::Enable(Handle, false);
                }
                else if (Started)
                {
                    InputContext context {Handle};
                    if (context.Value)
                        ImmNotifyIME(context.Value, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
                }
                RemoveWindowSubclass(Handle, Procedure, UINT_PTR(this));
            }

            void Position(glm::vec2 bottom, glm::vec4 bounds) override
            {
                if (!Handle)
                    return;
                Win32InputMethod::Enable(Handle, GetFocus() == Handle);
                auto client = [&](glm::vec2 p) {
                    POINT point {LONG(std::lround(p.x)), LONG(std::lround(p.y))};
                    if (Desktop)
                        ScreenToClient(Handle, &point);
                    return point;
                };
                InputContext context {Handle};
                if (!context.Value)
                    return;
                auto            a = client(glm::vec2(bounds)), b = client({bounds.z, bounds.w});
                CANDIDATEFORM   candidate {0, CFS_EXCLUDE, client(bottom), {a.x, a.y, b.x, b.y}};
                COMPOSITIONFORM composition {CFS_POINT, candidate.ptCurrentPos, {}};
                ImmSetCompositionWindow(context.Value, &composition);
                ImmSetCandidateWindow(context.Value, &candidate);
            }

            void Read(HIMC context, LPARAM flags)
            {
                auto read = [&](DWORD part) {
                    LONG           bytes = ImmGetCompositionStringW(context, part, nullptr, 0);
                    std::u16string text;
                    if (bytes > 0)
                    {
                        text.resize(size_t(bytes) / sizeof(char16_t));
                        LONG copied = ImmGetCompositionStringW(context, part, text.data(), DWORD(bytes));
                        text.resize(copied > 0 ? size_t(copied) / sizeof(char16_t) : 0);
                    }
                    return text;
                };
                if (flags & GCS_RESULTSTR)
                    Events.push_back({Kind::Commit, UIFromUTF16(read(GCS_RESULTSTR))});
                if (flags & (GCS_COMPSTR | GCS_CURSORPOS))
                {
                    if (flags & GCS_RESULTSTR)
                        Events.push_back({Kind::Start});
                    auto text   = read(GCS_COMPSTR);
                    LONG offset = ImmGetCompositionStringW(context, GCS_CURSORPOS, nullptr, 0);
                    auto prefix = std::u16string_view(text).substr(0, size_t(offset));
                    Events.push_back({Kind::Update, UIFromUTF16(text), UIFromUTF16(prefix).size()});
                }
            }

            static LRESULT CALLBACK
            Procedure(HWND hwnd, UINT message, WPARAM key, LPARAM flags, UINT_PTR id, DWORD_PTR data)
            {
                auto& self = *reinterpret_cast<WindowsInputMethod*>(data);
                switch (message)
                {
                    case WM_IME_STARTCOMPOSITION:
                        self.Started = true;
                        self.Events.push_back({Kind::Start});
                        return 0;
                    case WM_IME_COMPOSITION: {
                        if (!self.Started)
                            return 0;
                        InputContext context {hwnd};
                        if (!context.Value)
                            break;
                        self.Read(context.Value, flags);
                        // DefWindowProc would translate the same result into WM_IME_CHAR.
                        return 0;
                    }
                    case WM_IME_ENDCOMPOSITION:
                        self.Events.push_back({Kind::End});
                        self.Started = false;
                        return 0;
                    case WM_IME_CHAR:
                        if (self.Started)
                            return 0;
                        break;
                    case WM_KEYDOWN:
                        if (self.Started &&
                            (key == VK_ESCAPE || key == VK_RETURN || (key >= VK_LEFT && key <= VK_DOWN)))
                            return 0;
                        break;
                    case WM_KILLFOCUS:
                        self.Events.clear();
                        self.Events.push_back({Kind::End});
                        self.Started = false;
                        break;
                    case WM_NCDESTROY:
                        if (GetPropW(hwnd, Win32InputMethod::GameField) == &self)
                            RemovePropW(hwnd, Win32InputMethod::GameField);
                        RemoveWindowSubclass(hwnd, Procedure, id);
                        self.Handle = nullptr;
                        break;
                }
                return DefSubclassProc(hwnd, message, key, flags);
            }
        };
    } // namespace
#endif

    std::shared_ptr<UIInputMethod> OpenInputMethod(void* window, bool desktop)
    {
#ifdef _WIN32
        auto hwnd   = glfwGetWin32Window(static_cast<GLFWwindow*>(window));
        auto method = std::make_shared<WindowsInputMethod>();
        if (SetWindowSubclass(hwnd, WindowsInputMethod::Procedure, UINT_PTR(method.get()), DWORD_PTR(method.get())))
        {
            if (!SetPropW(hwnd, Win32InputMethod::GameField, method.get()))
            {
                CORE_WARN("Cannot enable text input for this window (Windows error {})", GetLastError());
                RemoveWindowSubclass(hwnd, WindowsInputMethod::Procedure, UINT_PTR(method.get()));
                return {};
            }
            method->Handle  = hwnd;
            method->Desktop = desktop;
            return method;
        }
        CORE_WARN("Cannot attach text input to the game window (Windows error {})", GetLastError());
#endif
        return {};
    }
} // namespace Kans
