#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Core/Base/Base.h"
#include "KeyCodes.h"
namespace Kans
{

    class Input
    {
    public:
        static KANS_API void Update();
        static KANS_API bool IsKeyPressed(KeyCode KeyCode);

        static KANS_API bool  IsMouseButtonPressed(MouseButton button);
        static KANS_API float GetMouseX();
        static KANS_API float GetMouseY();

        static KANS_API void SetCursorMode(CursorMode mode);
        // The native window the game reads keys, buttons and the pointer from (the editor's Play in a
        // window of its own); null: the application's window. The cursor mode stays the application's.
        static KANS_API void* GameNativeWindow();
        static KANS_API void  SetGameWindow(void* nativeWindow);

        static KANS_API std::pair<float, float> GetMousePosition();
    };

} // namespace Kans