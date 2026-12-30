#pragma once
namespace Kans::SceneFields
{
    inline constexpr const char* projections[]    = {"Perspective", "Orthographic"};
    inline constexpr const char* types[]          = {"Static", "Dynamic", "Kinematic"};
    inline constexpr const char* detections[]     = {"Discrete", "Continuous (CCD)", "Speculative"};
    inline constexpr const char* interpolations[] = {"None", "Interpolate"};
    inline constexpr const char* modes[]          = {"Average", "Minimum", "Multiply", "Maximum"};
    inline constexpr const char* axes[]           = {"X", "Y", "Z"};
    inline constexpr const char* shapes[]         = {"Capsule", "Box"};
    inline constexpr const char* models[]         = {"None", "Inverse", "Linear", "Exponential"};
    inline constexpr const char* horizontal[]     = {"Left", "Center", "Right"};
    inline constexpr const char* vertical[]       = {"Top", "Middle", "Bottom", "Baseline"};
    inline constexpr const char* overflow[]       = {"Overflow", "Wrap", "Ellipsis", "Shrink to Fit"};
    inline constexpr const char* billboard[]      = {"None", "Face Camera", "Upright"};
    inline constexpr float       FovLower = 1, FovUpper = 179, RangeUpper = 10000, WrapUpper = 1000;
    inline constexpr int         SamplesLower = 16, SamplesUpper = 64;

    struct NumericField
    {
        const char* Path;
        const char* Label;
        float       Lower, Upper;
        const char* Unit;
    };
    inline constexpr NumericField TextSize {"TextComponent.Size", "Size", 0.001f, 100.0f, "m"};
    inline constexpr NumericField TextLineSpacing {"TextComponent.LineSpacing", "Line Spacing", 0.1f, 10.0f, "ratio"};
    inline constexpr NumericField TextLetterSpacing {"TextComponent.LetterSpacing",
                                                     "Letter Spacing",
                                                     -1.0f,
                                                     1.0f,
                                                     "em"};
    inline constexpr NumericField TextOutlineWidth {"TextComponent.OutlineWidth", "Width", 0.0f, 0.5f, "em"};
    inline constexpr NumericField TextShadowSoftness {"TextComponent.ShadowSoftness", "Softness", 0.0f, 0.5f, "em"};
    inline constexpr NumericField RigidBodyMass {"RigidBodyComponent.Mass", "Mass", 0.0001f, 1.0e7f, "kg"};
    inline constexpr NumericField RigidBodyLinearDamping {"RigidBodyComponent.LinearDamping",
                                                          "Linear damping",
                                                          0.0f,
                                                          1000.0f,
                                                          ""};
    inline constexpr NumericField RigidBodyAngularDamping {"RigidBodyComponent.AngularDamping",
                                                           "Angular damping",
                                                           0.0f,
                                                           1000.0f,
                                                           ""};
    inline constexpr NumericField RigidBodyGravityScale {"RigidBodyComponent.GravityScale",
                                                         "Gravity scale",
                                                         -100.0f,
                                                         100.0f,
                                                         ""};
    inline constexpr NumericField RigidBodyWindArea {"RigidBodyComponent.WindArea", "Area", 0.0f, 1.0e4f, "m²"};
    inline constexpr NumericField RigidBodyDragCoefficient {"RigidBodyComponent.DragCoefficient",
                                                            "Drag coefficient",
                                                            0.0f,
                                                            100.0f,
                                                            ""};
    inline constexpr NumericField RigidBodyAirDensity {"RigidBodyComponent.AirDensity",
                                                       "Air density",
                                                       0.0f,
                                                       100.0f,
                                                       "kg/m³"};
    inline constexpr NumericField CharacterControllerRadius {"CharacterControllerComponent.Radius",
                                                             "Radius",
                                                             0.001f,
                                                             1000.0f,
                                                             "m"};
    inline constexpr NumericField CharacterControllerStepOffset {"CharacterControllerComponent.StepOffset",
                                                                 "Step offset",
                                                                 0.0f,
                                                                 100.0f,
                                                                 "m"};
    inline constexpr NumericField CharacterControllerSkinWidth {"CharacterControllerComponent.SkinWidth",
                                                                "Skin width",
                                                                0.0001f,
                                                                10.0f,
                                                                "m"};
    inline constexpr NumericField CharacterControllerMinMoveDistance {"CharacterControllerComponent.MinMoveDistance",
                                                                      "Min move distance",
                                                                      0.0f,
                                                                      10.0f,
                                                                      "m"};
    inline constexpr NumericField CharacterControllerSnapDistance {"CharacterControllerComponent.SnapDistance",
                                                                   "Ground snap",
                                                                   0.0f,
                                                                   10.0f,
                                                                   "m"};
    inline constexpr NumericField CharacterControllerMass {"CharacterControllerComponent.Mass",
                                                           "Mass",
                                                           0.001f,
                                                           1.0e6f,
                                                           "kg"};
    inline constexpr NumericField CharacterControllerPushForceScale {"CharacterControllerComponent.PushForceScale",
                                                                     "Force scale",
                                                                     0.0f,
                                                                     100.0f,
                                                                     ""};
    inline constexpr NumericField JointInvMassScaleA {"JointComponent.InvMassScaleA",
                                                      "Inverse mass A",
                                                      0.0f,
                                                      100.0f,
                                                      ""};
    inline constexpr NumericField JointInvMassScaleB {"JointComponent.InvMassScaleB",
                                                      "Inverse mass B",
                                                      0.0f,
                                                      100.0f,
                                                      ""};
    inline constexpr NumericField JointInvInertiaScaleA {"JointComponent.InvInertiaScaleA",
                                                         "Inverse inertia A",
                                                         0.0f,
                                                         100.0f,
                                                         ""};
    inline constexpr NumericField JointInvInertiaScaleB {"JointComponent.InvInertiaScaleB",
                                                         "Inverse inertia B",
                                                         0.0f,
                                                         100.0f,
                                                         ""};
    inline constexpr NumericField JointHingeLimitStiffness {"JointComponent.HingeLimitStiffness",
                                                            "Stiffness",
                                                            0.0f,
                                                            1.0e9f,
                                                            ""};
    inline constexpr NumericField JointHingeLimitDamping {"JointComponent.HingeLimitDamping",
                                                          "Damping",
                                                          0.0f,
                                                          1.0e9f,
                                                          ""};
    inline constexpr NumericField JointHingeSpringStiffness {"JointComponent.HingeSpringStiffness",
                                                             "Stiffness",
                                                             0.0f,
                                                             1.0e9f,
                                                             ""};
    inline constexpr NumericField JointHingeSpringDamping {"JointComponent.HingeSpringDamping",
                                                           "Damping",
                                                           0.0f,
                                                           1.0e9f,
                                                           ""};
    inline constexpr NumericField JointSliderLimitStiffness {"JointComponent.SliderLimitStiffness",
                                                             "Stiffness",
                                                             0.0f,
                                                             1.0e9f,
                                                             ""};
    inline constexpr NumericField JointSliderLimitDamping {"JointComponent.SliderLimitDamping",
                                                           "Damping",
                                                           0.0f,
                                                           1.0e9f,
                                                           ""};
    inline constexpr NumericField JointSliderTargetPosition {"JointComponent.SliderTargetPosition",
                                                             "Target position",
                                                             -1.0e5f,
                                                             1.0e5f,
                                                             "m"};
    inline constexpr NumericField JointSliderTargetVelocity {"JointComponent.SliderTargetVelocity",
                                                             "Target velocity",
                                                             -1.0e5f,
                                                             1.0e5f,
                                                             "m/s"};
    inline constexpr NumericField JointSliderDriveStiffness {"JointComponent.SliderDriveStiffness",
                                                             "Stiffness",
                                                             0.0f,
                                                             1.0e9f,
                                                             ""};
    inline constexpr NumericField JointSliderDriveDamping {"JointComponent.SliderDriveDamping",
                                                           "Damping",
                                                           0.0f,
                                                           1.0e9f,
                                                           ""};
    inline constexpr NumericField JointSphericalLimitStiffness {"JointComponent.SphericalLimitStiffness",
                                                                "Stiffness",
                                                                0.0f,
                                                                1.0e9f,
                                                                ""};
    inline constexpr NumericField JointSphericalLimitDamping {"JointComponent.SphericalLimitDamping",
                                                              "Damping",
                                                              0.0f,
                                                              1.0e9f,
                                                              ""};
    inline constexpr NumericField JointDistanceStiffness {"JointComponent.DistanceStiffness",
                                                          "Stiffness",
                                                          0.0f,
                                                          1.0e9f,
                                                          ""};
    inline constexpr NumericField JointDistanceDamping {"JointComponent.DistanceDamping", "Damping", 0.0f, 1.0e9f, ""};
    inline constexpr NumericField JointDistanceTolerance {"JointComponent.DistanceTolerance",
                                                          "Tolerance",
                                                          0.0f,
                                                          10.0f,
                                                          "m"};
    inline constexpr NumericField JointD6LinearStiffness {"JointComponent.D6LinearStiffness",
                                                          "Linear stiffness",
                                                          0.0f,
                                                          1.0e9f,
                                                          ""};
    inline constexpr NumericField JointD6LinearDamping {"JointComponent.D6LinearDamping",
                                                        "Linear damping",
                                                        0.0f,
                                                        1.0e9f,
                                                        ""};
    inline constexpr NumericField JointD6AngularStiffness {"JointComponent.D6AngularStiffness",
                                                           "Angular stiffness",
                                                           0.0f,
                                                           1.0e9f,
                                                           ""};
    inline constexpr NumericField JointD6AngularDamping {"JointComponent.D6AngularDamping",
                                                         "Angular damping",
                                                         0.0f,
                                                         1.0e9f,
                                                         ""};
    inline constexpr NumericField AudioSourcePitch {"AudioSourceComponent.Pitch", "Pitch", 0.01f, 4.0f, "ratio"};
    inline constexpr NumericField AudioSourcePan {"AudioSourceComponent.Pan", "Pan", -1.0f, 1.0f, ""};
    inline constexpr NumericField AudioSourceMinDistance {"AudioSourceComponent.MinDistance",
                                                          "Min distance",
                                                          0.001f,
                                                          100000.0f,
                                                          "m"};
    inline constexpr NumericField AudioSourceRolloff {"AudioSourceComponent.Rolloff", "Rolloff", 0.0f, 100.0f, ""};
    inline constexpr NumericField AudioSourceDopplerFactor {"AudioSourceComponent.DopplerFactor",
                                                            "Doppler",
                                                            0.0f,
                                                            10.0f,
                                                            ""};
    inline constexpr NumericField AudioSourceConeOuterAngle {"AudioSourceComponent.ConeOuterAngle",
                                                             "Outer angle",
                                                             0.0f,
                                                             360.0f,
                                                             "degrees"};
    inline constexpr NumericField AudioSourceConeOuterGain {"AudioSourceComponent.ConeOuterGain",
                                                            "Outer gain",
                                                            0.0f,
                                                            1.0f,
                                                            ""};
    inline constexpr NumericField Limits[] = {TextSize,
                                              TextLineSpacing,
                                              TextLetterSpacing,
                                              TextOutlineWidth,
                                              TextShadowSoftness,
                                              RigidBodyMass,
                                              RigidBodyLinearDamping,
                                              RigidBodyAngularDamping,
                                              RigidBodyGravityScale,
                                              RigidBodyWindArea,
                                              RigidBodyDragCoefficient,
                                              RigidBodyAirDensity,
                                              CharacterControllerRadius,
                                              CharacterControllerStepOffset,
                                              CharacterControllerSkinWidth,
                                              CharacterControllerMinMoveDistance,
                                              CharacterControllerSnapDistance,
                                              CharacterControllerMass,
                                              CharacterControllerPushForceScale,
                                              JointInvMassScaleA,
                                              JointInvMassScaleB,
                                              JointInvInertiaScaleA,
                                              JointInvInertiaScaleB,
                                              JointHingeLimitStiffness,
                                              JointHingeLimitDamping,
                                              JointHingeSpringStiffness,
                                              JointHingeSpringDamping,
                                              JointSliderLimitStiffness,
                                              JointSliderLimitDamping,
                                              JointSliderTargetPosition,
                                              JointSliderTargetVelocity,
                                              JointSliderDriveStiffness,
                                              JointSliderDriveDamping,
                                              JointSphericalLimitStiffness,
                                              JointSphericalLimitDamping,
                                              JointDistanceStiffness,
                                              JointDistanceDamping,
                                              JointDistanceTolerance,
                                              JointD6LinearStiffness,
                                              JointD6LinearDamping,
                                              JointD6AngularStiffness,
                                              JointD6AngularDamping,
                                              AudioSourcePitch,
                                              AudioSourcePan,
                                              AudioSourceMinDistance,
                                              AudioSourceRolloff,
                                              AudioSourceDopplerFactor,
                                              AudioSourceConeOuterAngle,
                                              AudioSourceConeOuterGain};
} // namespace Kans::SceneFields
