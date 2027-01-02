#pragma once
#include "Kans3D/Core/Events/ApplicationEvent.h"
#include "Kans3D/Core/Events/KeyEvent.h"
#include "Kans3D/Core/Events/MouseEvent.h"
#include "Kans3D/Core/Layer.h"
#include "Kans3D/RHI/ImGuiRenderer.h"
namespace Kans
{
    class ImGuiLayer : public Layer
    {
    public:
        ImGuiLayer();
        ~ImGuiLayer();

        virtual void OnAttach() override;
        virtual void OnDetach() override;
        virtual void OnImGuiRender() override;
        virtual void OnEvent(Event& event) override;

        void BlockEvents(bool block) { m_BlokEvents = block; }
        static bool ShouldRunFrame(bool mainVisible);
        void Begin();
        void End();

    public:

    private:
        std::unique_ptr<RenderHardware::ImGuiRenderer> m_Renderer;
        float m_Time       = 0.0f;
        bool  m_BlokEvents = false;
    };

} // namespace Kans