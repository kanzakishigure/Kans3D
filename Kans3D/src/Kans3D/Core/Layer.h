#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Core/Base/Base.h"
#include "Kans3D/Core/Events/Event.h"
#include "Kans3D/Core/TimeStep.h"
namespace Kans
{
    class KANS_TYPE_API Layer
    {
    public:
        KANS_API Layer(const std::string& name = "Layer");
        virtual KANS_API ~Layer();
        virtual void OnAttach() {}
        virtual void OnDetach() {}
        virtual void OnMinimized() {}
        virtual void OnUpdate(TimeStep ts) {}
        virtual void OnImGuiRender() {}
        virtual void OnEvent(Event& event) {}

        inline const std::string& GetName() const { return m_DebugName; }

    protected:
        std::string m_DebugName;
    };
} // namespace Kans