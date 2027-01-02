#pragma once
#include <imgui.h>
#include <chrono>
#include "Kans3D/Asset/Runtime/ShaderData.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/RHI/RHI.h"

namespace Kans::Player
{
    // Linux starts with the game's first renderer frame. Use the same shader
    // as the Windows startup window, compiled to SPIR-V at build time.
    class RendererLogo
    {
        using Clock = std::chrono::steady_clock;
        Clock::time_point                                       Start {};
        RenderHardware::Handle<RenderHardware::ComputePipeline> Pipeline;
        RenderHardware::Handle<RenderHardware::BindGroupLayout> Layout;
        RenderHardware::Handle<RenderHardware::Texture>         Image;
        bool                                                    Still = false;

        void Render(RenderHardware::Device& device, uint32_t width, uint32_t height, float frame)
        {
            using namespace RenderHardware;
            if (!Pipeline)
            {
                static constexpr uint32_t code[] =
#include "RendererLogo.inc"
                    ;
                ShaderData data;
                data.DebugName = "Engine logo";
                data.Code.Modules.push_back(
                    {ShaderProductStage::Compute, "main", ShaderWords(std::begin(code), std::end(code))});
                Layout = device.CreateBindGroupLayout(
                    {0, {{0, BindingType::UniformBuffer}, {1, BindingType::StorageTexture}}});
                Pipeline = device.CreateComputePipeline({device.CreateShader(data), {Layout}, 0, data.DebugName});
            }
            if (!Image || Image->GetDesc().Width != width || Image->GetDesc().Height != height)
            {
                TextureDesc desc;
                desc.Width       = width;
                desc.Height      = height;
                desc.PixelFormat = Format::RGBA32Float;
                desc.Usage       = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::Storage;
                Image            = device.CreateTexture(desc);
                Still            = false;
            }
            if (Still)
                return;
            const float view[] = {float(width), float(height), frame, 0.f};
            auto        buffer = device.CreateBuffer({sizeof(view), BufferUsage::Uniform, MemoryUsage::Upload});
            buffer->Write(0, view, sizeof(view));
            auto commands = device.CreateCommandList();
            commands->BindComputePipeline(Pipeline);
            commands->BindGroup(
                device.CreateBindGroup({Layout, {{0, buffer}, {1, {}, 0, 0, Image, {}, TextureSubresource {}}}}));
            commands->Dispatch((width + 15) / 16, (height + 15) / 16, 1);
            device.Submit(commands);
            Still = frame >= 80.f;
        }

    public:
        void Presented(Clock::time_point now = Clock::now())
        {
            if (Start == Clock::time_point {})
                Start = now;
        }

        bool Finished(Clock::time_point now = Clock::now()) const
        {
            return Start != Clock::time_point {} && now - Start >= std::chrono::seconds(2);
        }

        void Draw(float opacity, Clock::time_point now = Clock::now())
        {
            const auto& io     = ImGui::GetIO();
            const auto  width  = uint32_t(io.DisplaySize.x * io.DisplayFramebufferScale.x);
            const auto  height = uint32_t(io.DisplaySize.y * io.DisplayFramebufferScale.y);
            if (!width || !height)
                return;
            auto        device = RenderHardware::GetSharedDevice();
            const float frame =
                Start == Clock::time_point {} ? 0.f : std::chrono::duration<float>(now - Start).count() * 60.f;
            Render(*device, width, height, frame);
            ImGui::GetBackgroundDrawList()->AddImage(static_cast<ImTextureID>(device->GetImGuiTextureID(Image)),
                                                     {0, 0},
                                                     io.DisplaySize,
                                                     {0, 0},
                                                     {1, 1},
                                                     IM_COL32(255, 255, 255, int(opacity * 255)));
        }
    };
} // namespace Kans::Player
