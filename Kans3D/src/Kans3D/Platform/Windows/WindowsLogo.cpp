#include "kspch.h"
#include "WindowsSplash.h"
#ifdef _WIN32
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include "EngineLogo.inc"

namespace Kans
{
    using Microsoft::WRL::ComPtr;

    // The game device may still be starting. This context and its staging image
    // belong to the logo alone. No second surface or swapchain owns the HWND.
    class WindowsLogo
    {
        ComPtr<ID3D11Device>              Device;
        ComPtr<ID3D11DeviceContext>       Context;
        ComPtr<ID3D11ComputeShader>       Shader;
        ComPtr<ID3D11Buffer>              View;
        ComPtr<ID3D11Texture2D>           Target, Readback;
        ComPtr<ID3D11UnorderedAccessView> Output;
        glm::ivec2                        Size {};

        static void Check(HRESULT result, const char* operation)
        {
            if (FAILED(result))
                throw std::system_error(result, std::system_category(), operation);
        }

        void Resize(glm::ivec2 size)
        {
            D3D11_TEXTURE2D_DESC desc {};
            desc.Width     = size.x;
            desc.Height    = size.y;
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format                                             = DXGI_FORMAT_R32_UINT;
            desc.BindFlags                                          = D3D11_BIND_UNORDERED_ACCESS;
            Check(Device->CreateTexture2D(&desc, nullptr, &Target), "Creating the logo image");
            Check(Device->CreateUnorderedAccessView(Target.Get(), nullptr, &Output), "Binding the logo image");
            desc.Usage          = D3D11_USAGE_STAGING;
            desc.BindFlags      = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            Check(Device->CreateTexture2D(&desc, nullptr, &Readback), "Creating the logo readback");
            Context->CSSetUnorderedAccessViews(0, 1, Output.GetAddressOf(), nullptr);
            Size = size;
        }

    public:
        WindowsLogo()
        {
            ComPtr<IDXGIFactory6> factory;
            ComPtr<IDXGIAdapter1> adapter;
            // Older systems without GPU preferences use the default hardware adapter.
            if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
                Check(factory->EnumAdapterByGpuPreference(
                          0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)),
                      "Selecting the logo adapter");
            Check(D3D11CreateDevice(adapter.Get(),
                                    adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                                    nullptr,
                                    0,
                                    nullptr,
                                    0,
                                    D3D11_SDK_VERSION,
                                    &Device,
                                    nullptr,
                                    &Context),
                  "Starting the logo device");
            Check(Device->CreateComputeShader(EngineLogoCode, sizeof(EngineLogoCode), nullptr, &Shader),
                  "Creating the logo shader");
            Context->CSSetShader(Shader.Get(), nullptr, 0);
            D3D11_BUFFER_DESC desc {};
            desc.ByteWidth = 16;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            Check(Device->CreateBuffer(&desc, nullptr, &View), "Creating the logo parameters");
            Context->CSSetConstantBuffers(0, 1, View.GetAddressOf());
        }

        void Render(glm::ivec2 size, float frame, std::vector<uint32_t>& pixels)
        {
            if (size != Size)
                Resize(size);
            const float view[] = {float(size.x), float(size.y), frame, 0.f};
            Context->UpdateSubresource(View.Get(), 0, nullptr, view, 0, 0);
            Context->Dispatch((size.x + 15) / 16, (size.y + 15) / 16, 1);
            Context->CopyResource(Readback.Get(), Target.Get());
            pixels.resize(size_t(size.x) * size.y);
            D3D11_MAPPED_SUBRESOURCE mapped {};
            Check(Context->Map(Readback.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Reading the logo image");
            auto* row = static_cast<const std::byte*>(mapped.pData);
            for (int y = 0; y < size.y; ++y)
            {
                std::memcpy(pixels.data() + size_t(y) * size.x, row, size.x * sizeof(uint32_t));
                row += mapped.RowPitch;
            }
            Context->Unmap(Readback.Get(), 0);
        }
    };

    void WindowsSplash::RenderLogo(glm::ivec2 size, float frame)
    {
        Image = {};
        if (!Logo)
            Logo = std::make_shared<WindowsLogo>();
        Logo->Render(size, frame, Pixels);
        Size = size;
    }
} // namespace Kans
#endif
