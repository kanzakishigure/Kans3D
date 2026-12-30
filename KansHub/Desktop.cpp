#include <cstdio>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Window.h"
#ifdef _WIN32
#include <windows.h>
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
#else
int main()
#endif
{
    namespace fs = std::filesystem;
    try
    {
        return Kans::Hub::RunWindow(Kans::KansFileSystem::GetExecutableDirectory() / "HubResources");
    }
    catch (const std::exception& e)
    {
#ifdef _WIN32
        MessageBoxW(nullptr, fs::u8path(e.what()).c_str(), L"Kans Hub", MB_ICONERROR);
#else
        std::fprintf(stderr, "Kans Hub: %s\n", e.what());
#endif
        return 1;
    }
}
