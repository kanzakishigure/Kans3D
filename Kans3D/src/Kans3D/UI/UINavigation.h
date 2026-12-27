#pragma once
#include "UIInstance.h"
namespace Kans
{
    struct ViewUI;
    namespace UINavigation
    {
        struct Choice
        {
            const ViewUI*          Surface;
            const UIRuntimeWidget* Widget;
            glm::vec2              Center;
            const TextLink* Link = nullptr;
        };
        std::vector<Choice> Collect(const std::vector<const ViewUI*>& surfaces, glm::vec2 pixels, const glm::mat4& vp);
        const Choice*
        Destination(const std::vector<Choice>&, const UIRuntimeWidget&, glm::vec2 originCenter, glm::vec2 axis);
    } // namespace UINavigation
} // namespace Kans
