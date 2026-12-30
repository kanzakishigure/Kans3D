#pragma once
#include "Kans3D/Scene/Entity.h"
namespace Kans
{
    class ScriptableEntity
    {
    public:
        virtual ~ScriptableEntity() = default;
        template<typename T>
        T& GetComponent()
        {
            return m_Entity.GetComponent<T>();
        }

        template<typename T, typename F>
        void PatchComponent(F&& edit)
        {
            m_Entity.PatchComponent<T>(std::forward<F>(edit));
        }
        template<typename T>
        void SetComponent(const T& value)
        {
            m_Entity.SetComponent<T>(value);
        }

    protected:
        virtual void OnUpdate(TimeStep ts) {}
        virtual void OnCreate() {}
        virtual void OnDestory() {}

    private:
        static void Destroy(ScriptableEntity* instance) noexcept;

        template<typename Callback>
        bool RunCallback(Callback&& callback)
        {
            ++m_CallbackDepth;
            struct CallbackGuard
            {
                ScriptableEntity* Instance;
                ~CallbackGuard()
                {
                    if (--Instance->m_CallbackDepth == 0 && Instance->m_DestroyPending)
                        Destroy(Instance);
                }
            } guard {this};
            std::forward<Callback>(callback)();
            return !m_DestroyPending;
        }

        Entity   m_Entity;
        unsigned m_CallbackDepth  = 0;
        bool     m_DestroyPending = false;
        friend class Scene;
        friend struct NativeScriptComponent;
    };

} // namespace Kans