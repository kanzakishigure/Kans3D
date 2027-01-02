#include "kspch.h"
#include "Animation.h"
#include "JointLimits.h"

namespace Kans
{
    void Animator::SolvePlanar(const BoundTwoBone& binding, AnimationPose& pose, glm::vec2 target)
    {
        const auto& chain = binding.Chain;
        const auto& ik    = binding.Data;
        // For each link, the remaining chain can reach an annulus. Intersect its
        // radii with the triangle inequality to solve the next elbow analytically.
        struct Link
        {
            double         Length = 0, Total = 0, Longest = 0;
            JointTransform Before;
        };
        std::vector<Link> links(chain.size());
        auto              position = [&](size_t i) { return glm::dvec2(m_IKModel[chain[i]][3]); };
        for (size_t i = chain.size(); i-- > 0;)
        {
            auto& link  = links[i];
            link.Before = pose.Local[chain[i]];
            if (i + 1 == chain.size())
                continue;
            link.Length  = glm::distance(position(i), position(i + 1));
            link.Total   = link.Length + links[i + 1].Total;
            link.Longest = std::fmax(link.Length, links[i + 1].Longest);
        }
        if (!(links.front().Total > 0))
            return;
        const auto   offset   = glm::dvec2(target) - position(0);
        const double distance = glm::length(offset);
        const double scale    = ik.Stretch ? std::fmax(1., distance / links.front().Total) : 1.;
        const double inner    = std::fmax(0., 2 * links.front().Longest - links.front().Total);
        auto         axis     = distance > 0 ? offset / distance : glm::dvec2(1, 0);
        auto         goal     = position(0) + axis * std::clamp(distance, inner, links.front().Total * scale);
        for (size_t i = 0; i + 1 < chain.size(); ++i)
        {
            auto j = chain[i], child = chain[i + 1];
            RefreshIK(pose, child);
            auto before = position(i + 1) - position(i);
            auto delta  = goal - position(i);
            auto reach  = glm::length(delta);
            if (reach > 0)
                axis = delta / reach;
            const auto& tail   = links[i + 1];
            double      length = links[i].Length * scale;
            if (!(length > 0))
                continue;
            double low     = std::fmax((2 * tail.Longest - tail.Total) * scale, std::abs(reach - length));
            double high    = std::fmin(tail.Total * scale, reach + length);
            double radius  = (low + high) * .5;
            double x       = reach > 0 ? (reach * reach + length * length - radius * radius) / (2 * reach) : 0;
            double h       = std::sqrt(std::fmax(0., length * length - x * x));
            auto   desired = axis * x + glm::dvec2(-axis.y, axis.x) * (ik.FlipBend ? -h : h);
            float  angle   = float(std::atan2(desired.y, desired.x) - std::atan2(before.y, before.x));
            RotateIK(pose, j, glm::angleAxis(angle, glm::vec3(0, 0, 1)) * m_IKRotations[j]);
            if (scale > 1)
            {
                pose.Local[child].Translation *= float(scale);
                m_IKDirty[child] = 1;
            }
        }
        for (size_t i = 0; i < chain.size(); ++i)
        {
            auto j = chain[i];
            if (ik.Weight < 1)
                pose.Local[j] = BlendJoint(links[i].Before, pose.Local[j], ik.Weight);
            if (m_IKLimits)
                m_IKLimits[j].Apply(*m_Skeleton, pose, j);
            m_IKDirty[j] = 1;
        }
    }
} // namespace Kans
