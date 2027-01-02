#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <yaml-cpp/yaml.h>
#include "Animation.h"
namespace Kans
{
    KANS_API const ClipRetargetSettings* FindClipRetarget(const std::vector<ClipRetargetSettings>&,
                                                          const AnimationClipData*);
    void                        ApplyClipRetarget(const SkeletonData&,
                                                  const BoundAnimationClip&,
                                                  const ClipRetargetSettings&,
                                                  double time,
                                                  AnimationPose&);
    KANS_API void AnalyzeFootContacts(const SkeletonData&, const BoundAnimationClip&, ClipRetargetSettings&);
    // Horizontal least squares; vertical scale is retained. Unobservable stride returns the existing scale.
    KANS_API glm::vec3
             EstimateRootTranslationScale(const SkeletonData&, const BoundAnimationClip&, const ClipRetargetSettings&);
    YAML::Node                        EncodeClipRetargets(const std::vector<ClipRetargetSettings>&);
    std::vector<ClipRetargetSettings> DecodeClipRetargets(const YAML::Node&);
} // namespace Kans
