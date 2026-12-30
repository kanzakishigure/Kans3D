case uint32_t(Scripting::ComponentType::FogVolumeComponent): {
    using Native = FogVolumeComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Shape, data, write);
        case 2:
            return Setting<Native>(e, c.Density, data, write);
        case 3:
            return Setting<Native>(e, c.Albedo, data, write);
        case 4:
            return Setting<Native>(e, c.Noise, data, write);
        case 5:
            return Setting<Native>(e, c.FollowWind, data, write);
        case 6:
            return Setting<Native>(e, c.NoiseScale, data, write);
        case 7:
            return Setting<Native>(e, c.NoiseAmount, data, write);
        case 8:
            return Setting<Native>(e, c.NoiseScroll, data, write);
        case 9:
            return Setting<Native>(e, c.EdgeFalloff, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::IKComponent): {
    using Native = IKComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field >= 50 && field <= 54)
    {
        const size_t slot = unsigned(index) >> 16;
        const size_t axis = index & 65535;
        if (slot >= c.JointLimits.size() || axis >= 3)
            return false;
        auto& limit = c.JointLimits[slot];
        if (field == 50)
            return Setting<Native>(e, limit.Axes[axis].Mode, data, write);
        if (field == 51)
            return Setting<Native>(e, limit.Axes[axis].Minimum, data, write);
        if (field == 52)
            return Setting<Native>(e, limit.Axes[axis].Maximum, data, write);
        if (field == 53)
        {
            if (!write)
                *static_cast<bool*>(data) = limit.TwistAxis.has_value();
            else if (limit.TwistAxis)
                EditSettings<Native>(e, [&](auto&) { limit.TwistAxis.reset(); });
            return true;
        }
        glm::vec3 next = limit.TwistAxis.value_or(glm::vec3(0));
        if (TransferRenderValue(next, data, write) || (write && !limit.TwistAxis))
            EditSettings<Native>(e, [&](auto&) { limit.TwistAxis = next; });
        return true;
    }
    if (field / 100 == 8)
    {
        const size_t parent = unsigned(index) >> 16;
        if (parent >= c.Constraints.size())
            return false;
        auto* solver = std::get_if<TwistDistribution>(&c.Constraints[parent].Data);
        if (!solver)
            return false;
        index &= 65535;
        auto& list = solver->Targets;
        if (field < 804)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 804:
                return Setting<Native>(e, list[index].Joint, data, write);
            case 805:
                return Setting<Native>(e, list[index].Weight, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 7)
    {
        const size_t parent = unsigned(index) >> 16;
        if (parent >= c.Constraints.size())
            return false;
        auto* solver = std::get_if<FootPlacementIK>(&c.Constraints[parent].Data);
        if (!solver)
            return false;
        index &= 65535;
        auto& list = solver->Legs;
        if (field < 704)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 704:
                return Setting<Native>(e, list[index].Hip, data, write);
            case 705:
                return Setting<Native>(e, list[index].Knee, data, write);
            case 706:
                return Setting<Native>(e, list[index].Ankle, data, write);
            case 707:
                return Setting<Native>(e, list[index].Toe, data, write);
            case 708:
                return Setting<Native>(e, list[index].DrivenConstraint, data, write);
            case 709:
                return Setting<Native>(e, list[index].FootHeight, data, write);
            case 710:
                return Setting<Native>(e, list[index].FootLength, data, write);
            case 711:
                return Setting<Native>(e, list[index].PoleEntity, data, write);
            case 712:
                return Setting<Native>(e, list[index].PoleDirection, data, write);
            case 713:
                return Setting<Native>(e, list[index].LockWeight, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 6)
    {
        const size_t parent = unsigned(index) >> 16;
        if (parent >= c.Constraints.size())
            return false;
        auto* solver = std::get_if<FullBodyIK>(&c.Constraints[parent].Data);
        if (!solver)
            return false;
        index &= 65535;
        auto& list = solver->Settings.Hints;
        if (field < 604)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 604:
                return Setting<Native>(e, list[index].Joint, data, write);
            case 605:
                return Setting<Native>(e, list[index].Axis, data, write);
            case 606:
                return Setting<Native>(e, list[index].Angle, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 5)
    {
        const size_t parent = unsigned(index) >> 16;
        if (parent >= c.Constraints.size())
            return false;
        auto* solver = std::get_if<FullBodyIK>(&c.Constraints[parent].Data);
        if (!solver)
            return false;
        index &= 65535;
        auto& list = solver->Settings.Stiffness;
        if (field < 504)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 504:
                return Setting<Native>(e, list[index].Joint, data, write);
            case 505:
                return Setting<Native>(e, list[index].Rotation, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 4)
    {
        const size_t parent = unsigned(index) >> 16;
        if (parent >= c.Constraints.size())
            return false;
        auto* solver = std::get_if<FullBodyIK>(&c.Constraints[parent].Data);
        if (!solver)
            return false;
        index &= 65535;
        auto& list = solver->Effectors;
        if (field < 404)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 404:
                return Setting<Native>(e, list[index].Joint, data, write);
            case 405:
                return Setting<Native>(e, list[index].PositionWeight, data, write);
            case 406:
                return Setting<Native>(e, list[index].RotationWeight, data, write);
            case 407:
                return Setting<Native>(e, list[index].Priority, data, write);
            case 408:
                return Setting<Native>(e, list[index].PullChain, data, write);
            case 409:
                return Setting<Native>(e, list[index].Target.Entity, data, write);
            case 410:
                return Setting<Native>(e, list[index].Target.Position, data, write);
            case 411:
                return Setting<Native>(e, list[index].Target.Rotation, data, write);
            case 412:
                return Setting<Native>(e, list[index].Target.Joint, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 3)
    {
        const size_t parent = unsigned(index) >> 16;
        if (parent >= c.Constraints.size())
            return false;
        auto* solver = std::get_if<LookAtIK>(&c.Constraints[parent].Data);
        if (!solver)
            return false;
        index &= 65535;
        auto& list = solver->Bones;
        if (field < 304)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 304:
                return Setting<Native>(e, list[index].Joint, data, write);
            case 305:
                return Setting<Native>(e, list[index].Weight, data, write);
            case 306:
                return Setting<Native>(e, list[index].Forward, data, write);
            case 307:
                return Setting<Native>(e, list[index].Up, data, write);
            case 308:
                return Setting<Native>(e, list[index].AimChild, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 1)
    {
        if (field < 104)
            return SettingList<Native>(e, c.Constraints, field % 100, data, index);
        if (size_t(index) >= c.Constraints.size())
            return false;
        auto& item = c.Constraints[index];
        switch (field)
        {

            case 118: {
                int kind = int(item.Data.index());
                if (!TransferRenderValue(kind, data, write))
                    return true;
                if (kind < 0 || kind > 5)
                    return false;
                EditSettings<Native>(e, [&](auto&) {
                    switch (kind)
                    {
                        case 0:
                            item.Data.emplace<TwoBoneIK>();
                            break;
                        case 1:
                            item.Data.emplace<LookAtIK>();
                            break;
                        case 2:
                            item.Data.emplace<CopyTransformIK>();
                            break;
                        case 3:
                            item.Data.emplace<FootPlacementIK>();
                            break;
                        case 4:
                            item.Data.emplace<FullBodyIK>();
                            break;
                        case 5:
                            item.Data.emplace<TwistDistribution>();
                            break;
                    }
                });
                return true;
            }
            case 119:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).Weight, data, write);
            case 120:
                return std::holds_alternative<LookAtIK>(item.Data) &&
                       Setting<Native>(e, std::get<LookAtIK>(item.Data).WorldUp, data, write);
            case 121:
                return std::holds_alternative<LookAtIK>(item.Data) &&
                       Setting<Native>(e, std::get<LookAtIK>(item.Data).Weight, data, write);
            case 122:
                return std::holds_alternative<LookAtIK>(item.Data) &&
                       Setting<Native>(e, std::get<LookAtIK>(item.Data).AngleLimit, data, write);
            case 123:
                return std::holds_alternative<LookAtIK>(item.Data) &&
                       Setting<Native>(e, std::get<LookAtIK>(item.Data).Target.Entity, data, write);
            case 124:
                return std::holds_alternative<LookAtIK>(item.Data) &&
                       Setting<Native>(e, std::get<LookAtIK>(item.Data).Target.Position, data, write);
            case 125:
                return std::holds_alternative<LookAtIK>(item.Data) &&
                       Setting<Native>(e, std::get<LookAtIK>(item.Data).Target.Rotation, data, write);
            case 126:
                return std::holds_alternative<LookAtIK>(item.Data) &&
                       Setting<Native>(e, std::get<LookAtIK>(item.Data).Target.Joint, data, write);
            case 127:
                return std::holds_alternative<CopyTransformIK>(item.Data) &&
                       Setting<Native>(e, std::get<CopyTransformIK>(item.Data).Source, data, write);
            case 128:
                return std::holds_alternative<CopyTransformIK>(item.Data) &&
                       Setting<Native>(e, std::get<CopyTransformIK>(item.Data).Joint, data, write);
            case 129:
                return std::holds_alternative<CopyTransformIK>(item.Data) &&
                       Setting<Native>(e, std::get<CopyTransformIK>(item.Data).CopyRotation, data, write);
            case 130:
                return std::holds_alternative<CopyTransformIK>(item.Data) &&
                       Setting<Native>(e, std::get<CopyTransformIK>(item.Data).CopyLocation, data, write);
            case 131:
                return std::holds_alternative<CopyTransformIK>(item.Data) &&
                       Setting<Native>(e, std::get<CopyTransformIK>(item.Data).WorldSpace, data, write);
            case 132:
                return std::holds_alternative<CopyTransformIK>(item.Data) &&
                       Setting<Native>(e, std::get<CopyTransformIK>(item.Data).Weight, data, write);
            case 133:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).Pelvis, data, write);
            case 134:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).GroundLayerMask, data, write);
            case 135:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).RayStartHeight, data, write);
            case 136:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).MaxStepDown, data, write);
            case 137:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).ContactBand, data, write);
            case 138:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).PelvisAdjustSpeed, data, write);
            case 139:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).PelvisMaxLower, data, write);
            case 140:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).PelvisMaxRaise, data, write);
            case 141:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).RotationWeight, data, write);
            case 142:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).RotationLimit, data, write);
            case 143:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).ContactSource, data, write);
            case 144:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).TrackMaxReach, data, write);
            case 145:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).Locking, data, write);
            case 146:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).LockYaw, data, write);
            case 147:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).LockSpeed, data, write);
            case 148:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).LockMaxDistance, data, write);
            case 149:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).ReleaseTime, data, write);
            case 150:
                return std::holds_alternative<FootPlacementIK>(item.Data) &&
                       Setting<Native>(e, std::get<FootPlacementIK>(item.Data).Weight, data, write);
            case 151:
                return std::holds_alternative<FullBodyIK>(item.Data) &&
                       Setting<Native>(e, std::get<FullBodyIK>(item.Data).Root, data, write);
            case 152:
                return std::holds_alternative<FullBodyIK>(item.Data) &&
                       Setting<Native>(e, std::get<FullBodyIK>(item.Data).Settings.Iterations, data, write);
            case 153:
                return std::holds_alternative<FullBodyIK>(item.Data) &&
                       Setting<Native>(e, std::get<FullBodyIK>(item.Data).Settings.Tolerance, data, write);
            case 154:
                return std::holds_alternative<FullBodyIK>(item.Data) &&
                       Setting<Native>(e, std::get<FullBodyIK>(item.Data).Settings.RootMode, data, write);
            case 155:
                return std::holds_alternative<FullBodyIK>(item.Data) &&
                       Setting<Native>(e, std::get<FullBodyIK>(item.Data).Settings.RootStiffness, data, write);
            case 156:
                return std::holds_alternative<TwistDistribution>(item.Data) &&
                       Setting<Native>(e, std::get<TwistDistribution>(item.Data).Source, data, write);
            case 157:
                return std::holds_alternative<TwistDistribution>(item.Data) &&
                       Setting<Native>(e, std::get<TwistDistribution>(item.Data).Driver, data, write);
            case 158:
                return std::holds_alternative<TwistDistribution>(item.Data) &&
                       Setting<Native>(e, std::get<TwistDistribution>(item.Data).Axis, data, write);
            case 159:
                return std::holds_alternative<TwistDistribution>(item.Data) &&
                       Setting<Native>(e, std::get<TwistDistribution>(item.Data).Remove, data, write);
            case 104:
                return Setting<Native>(e, item.Name, data, write);
            case 105:
                return Setting<Native>(e, item.Enabled, data, write);
            case 106:
                return Setting<Native>(e, item.Weight, data, write);
            case 107:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).Target.Entity, data, write);
            case 108:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).Target.Position, data, write);
            case 109:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).Target.Rotation, data, write);
            case 110:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).Target.Joint, data, write);
            case 111:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).Root, data, write);
            case 112:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).Middle, data, write);
            case 113:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).End, data, write);
            case 114:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).PoleEntity, data, write);
            case 115:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).PoleDirection, data, write);
            case 116:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).RotationWeight, data, write);
            case 117:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).Stretch, data, write);
            case 160:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).Planar, data, write);
            case 161:
                return std::holds_alternative<TwoBoneIK>(item.Data) &&
                       Setting<Native>(e, std::get<TwoBoneIK>(item.Data).FlipBend, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 2)
    {
        if (field < 204)
            return SettingList<Native>(e, c.JointLimits, field % 100, data, index);
        if (size_t(index) >= c.JointLimits.size())
            return false;
        auto& item = c.JointLimits[index];
        switch (field)
        {
            case 204:
                return Setting<Native>(e, item.Joint, data, write);
            case 205:
                return Setting<Native>(e, item.Enabled, data, write);
            case 206:
                return Setting<Native>(e, item.ReferenceRotation, data, write);
            case 207:
                return Setting<Native>(e, item.Mode, data, write);
            case 208:
                return Setting<Native>(e, item.Swing, data, write);
            case 209:
                return Setting<Native>(e, item.TwistMinimum, data, write);
            case 210:
                return Setting<Native>(e, item.TwistMaximum, data, write);
            default:
                return false;
        }
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Skeleton, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::ShapeKeysComponent): {
    using Native = ShapeKeysComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field >= 80)
        return ShapeWeight(e, field, data, write, index);
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Expression, data, write);
        case 2:
            return Setting<Native>(e, c.Skeleton, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::AimConstraintComponent): {
    using Native = AimConstraintComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field == 60)
        return scene.GetAimConstraintTarget(e, *static_cast<glm::vec3*>(data));
    if (field == 101 && c.Sources.size() >= 256)
        return false;
    if (field / 100 == 1)
    {
        if (field < 104)
            return SettingList<Native>(e, c.Sources, field % 100, data, index);
        if (size_t(index) >= c.Sources.size())
            return false;
        auto& item = c.Sources[index];
        switch (field)
        {
            case 104:
                return Setting<Native>(e, item.Entity, data, write);
            case 105:
                return Setting<Native>(e, item.Weight, data, write);
            case 106:
                return Setting<Native>(e, item.Joint, data, write);
            case 107:
                return Setting<Native>(e, item.Offset, data, write);
            default:
                return false;
        }
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Active, data, write);
        case 2:
            return Setting<Native>(e, c.Weight, data, write);
        case 3:
            return Setting<Native>(e, c.AimAxis, data, write);
        case 4:
            return Setting<Native>(e, c.UpAxis, data, write);
        case 5:
            return Setting<Native>(e, c.WorldUp, data, write);
        case 6:
            return Setting<Native>(e, c.UpObject, data, write);
        case 7:
            return Setting<Native>(e, c.LimitsEnabled, data, write);
        case 8:
            return Setting<Native>(e, c.MinRotation, data, write);
        case 9:
            return Setting<Native>(e, c.MaxRotation, data, write);
        case 10:
            return Setting<Native>(e, c.MaxAngularSpeed, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::MultiParentConstraintComponent): {
    using Native = MultiParentConstraintComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field == 60)
        return scene.SetParentOffset(e, size_t(index));
    if (field == 61)
        return scene.SwitchSpace(e, size_t(index));
    if (field == 62)
    {
        ParentSource source;
        source.Entity = *static_cast<uint64_t*>(data);
        return scene.AddParentSource(e, source);
    }
    if (field == 101 && c.Sources.size() >= 256)
        return false;
    if (write && c.MaintainOffset && size_t(index) < c.Sources.size() && (field == 104 || field == 106))
    {
        auto&       source  = c.Sources[index];
        const auto* text    = static_cast<ScriptText*>(data);
        bool        changed = field == 104 ? uint64_t(source.Entity) != *static_cast<uint64_t*>(data) :
                                             source.Joint != std::string_view(text->Bytes, text->Length);
        if (!changed)
            return true;
        if (field == 104)
            Setting<Native>(e, source.Entity, data, true);
        else
            Setting<Native>(e, source.Joint, data, true);
        scene.SetParentOffset(e, size_t(index));
        return true;
    }
    if (field / 100 == 1)
    {
        if (field < 104)
            return SettingList<Native>(e, c.Sources, field % 100, data, index);
        if (size_t(index) >= c.Sources.size())
            return false;
        auto& item = c.Sources[index];
        switch (field)
        {
            case 104:
                return Setting<Native>(e, item.Entity, data, write);
            case 105:
                return Setting<Native>(e, item.Weight, data, write);
            case 106:
                return Setting<Native>(e, item.Joint, data, write);
            case 107:
                return Setting<Native>(e, item.Offset, data, write);
            case 108:
                return Setting<Native>(e, item.Rotation, data, write);
            default:
                return false;
        }
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Active, data, write);
        case 2:
            return Setting<Native>(e, c.MaintainOffset, data, write);
        case 3:
            return Setting<Native>(e, c.Weight, data, write);
        case 4:
            return Setting<Native>(e, c.PositionAxes.x, data, write);
        case 5:
            return Setting<Native>(e, c.PositionAxes.y, data, write);
        case 6:
            return Setting<Native>(e, c.PositionAxes.z, data, write);
        case 7:
            return Setting<Native>(e, c.RotationAxes.x, data, write);
        case 8:
            return Setting<Native>(e, c.RotationAxes.y, data, write);
        case 9:
            return Setting<Native>(e, c.RotationAxes.z, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::PoseDriverComponent): {
    using Native = PoseDriverComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field / 100 == 9)
    {
        const size_t parent = unsigned(index) >> 21;
        const size_t child  = (index >> 11) & 1023;
        index &= 2047;
        if (parent >= c.Drivers.size())
            return false;
        auto& entry = c.Drivers[parent];
        if (child >= entry.Outputs.size())
            return false;
        auto& list = entry.Outputs[child].Curve.Keys;
        if (field == 950)
            return Setting<Native>(e, entry.Outputs[child].Curve.Interpolation, data, write);
        if (field < 904)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 904:
                return Setting<Native>(e, list[index].Time, data, write);
            case 905:
                return Setting<Native>(e, list[index].Value, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 8)
    {
        const size_t parent = unsigned(index) >> 21;
        const size_t child  = (index >> 11) & 1023;
        index &= 2047;
        if (parent >= c.Drivers.size())
            return false;
        auto& entry = c.Drivers[parent];
        if (child >= entry.Samples.size())
            return false;
        auto& list = entry.Samples[child].Outputs;
        if (field < 804)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 804:
                return Setting<Native>(e, list[index], data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 7)
    {
        const size_t parent = unsigned(index) >> 21;
        const size_t child  = (index >> 11) & 1023;
        index &= 2047;
        if (parent >= c.Drivers.size())
            return false;
        auto& entry = c.Drivers[parent];
        if (child >= entry.Samples.size())
            return false;
        auto& list = entry.Samples[child].Inputs;
        if (field < 704)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 704:
                return Setting<Native>(e, list[index], data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 6)
    {
        const size_t parent = unsigned(index) >> 16;
        if (parent >= c.Drivers.size())
            return false;
        auto& list = c.Drivers[parent].Samples;
        index &= 65535;
        if (field < 604)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            default:
                return false;
        }
    }
    if (field / 100 == 5)
    {
        const size_t parent = unsigned(index) >> 16;
        if (parent >= c.Drivers.size())
            return false;
        auto& list = c.Drivers[parent].Outputs;
        index &= 65535;
        if (field < 504)
            return PoseColumns(e, c.Drivers[parent], list, field % 100, data, index, &PoseSample::Outputs);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 504:
                return Setting<Native>(e, list[index].Name, data, write);
            case 505:
                return Setting<Native>(e, list[index].Target, data, write);
            case 506:
                return Setting<Native>(e, list[index].Kind, data, write);
            case 507:
                return Setting<Native>(e, list[index].Axis, data, write);
            case 508:
                return Setting<Native>(e, list[index].Replace, data, write);
            case 509:
                return Setting<Native>(e, list[index].Clamp, data, write);
            case 510:
                return Setting<Native>(e, list[index].Lower, data, write);
            case 511:
                return Setting<Native>(e, list[index].Upper, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 4)
    {
        const size_t parent = unsigned(index) >> 16;
        if (parent >= c.Drivers.size())
            return false;
        auto& list = c.Drivers[parent].Inputs;
        index &= 65535;
        if (field < 404)
            return PoseColumns(e, c.Drivers[parent], list, field % 100, data, index, &PoseSample::Inputs);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 404:
                return Setting<Native>(e, list[index].Kind, data, write);
            case 405:
                return Setting<Native>(e, list[index].Joint, data, write);
            case 406:
                return Setting<Native>(e, list[index].Other, data, write);
            case 407:
                return Setting<Native>(e, list[index].Driver, data, write);
            case 408:
                return Setting<Native>(e, list[index].EntityA, data, write);
            case 409:
                return Setting<Native>(e, list[index].EntityB, data, write);
            case 410:
                return Setting<Native>(e, list[index].Axis, data, write);
            case 411:
                return Setting<Native>(e, list[index].Reference, data, write);
            case 412:
                return Setting<Native>(e, list[index].Scale, data, write);
            case 413:
                return Setting<Native>(e, list[index].Weight, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 1)
    {
        if (field < 104)
            return SettingList<Native>(e, c.Drivers, field % 100, data, index);
        if (size_t(index) >= c.Drivers.size())
            return false;
        auto& item = c.Drivers[index];
        switch (field)
        {
            case 104:
                return Setting<Native>(e, item.Name, data, write);
            case 105:
                return Setting<Native>(e, item.Solver, data, write);
            case 106:
                return Setting<Native>(e, item.Radius, data, write);
            default:
                return false;
        }
    }
    switch (field)
    {
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::SurfaceAnchorComponent): {
    using Native = SurfaceAnchorComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field == 60 || field == 61)
    {
        auto next = c;
        if (field == 60)
        {
            auto source = scene.GetEntityByUUID(c.Mesh);
            if (!source)
                return false;
            auto mesh = scene.ResolveMesh(source);
            if (!mesh || !AnchorSurface {*mesh, nullptr, glm::mat4(1), true}.Closest(next, c.Rest))
                return false;
        }
        else if (!scene.BindAnchor(next, *static_cast<glm::vec3*>(data)))
            return false;
        if (next != c)
            e.SetComponent<Native>(next);
        return true;
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Mesh, data, write);
        case 2:
            return Setting<Native>(e, c.Section, data, write);
        case 3:
            return Setting<Native>(e, c.Triangle, data, write);
        case 4:
            return Setting<Native>(e, c.Topology, data, write);
        case 5:
            return Setting<Native>(e, c.Barycentric, data, write);
        case 6:
            return Setting<Native>(e, c.Rest, data, write);
        case 7:
            return Setting<Native>(e, c.Offset, data, write);
        case 8:
            return Setting<Native>(e, c.PositionWeight, data, write);
        case 9:
            return Setting<Native>(e, c.RotationWeight, data, write);
        case 10:
            return Setting<Native>(e, c.OffsetWeight, data, write);
        case 11:
            return Setting<Native>(e, c.Smooth, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::AudioListenerComponent): {
    using Native = AudioListenerComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Active, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::AudioReverbZoneComponent): {
    using Native = AudioReverbZoneComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Shape, data, write);
        case 2:
            return Setting<Native>(e, c.Radius, data, write);
        case 3:
            return Setting<Native>(e, c.FadeDistance, data, write);
        case 4:
            return Setting<Native>(e, c.HalfExtents, data, write);
        case 5:
            return Setting<Native>(e, c.Bus, data, write);
        case 6:
            return Setting<Native>(e, c.SendDb, data, write);
        case 7:
            return Setting<Native>(e, c.Priority, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::GeometryCacheComponent): {
    using Native = GeometryCacheComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Asset, data, write);
        case 2:
            return Setting<Native>(e, c.Start, data, write);
        case 3:
            return Setting<Native>(e, c.End, data, write);
        case 4:
            return Setting<Native>(e, c.Offset, data, write);
        case 5:
            return Setting<Native>(e, c.Rate, data, write);
        case 6:
            return Setting<Native>(e, c.Timeline, data, write);
        case 7:
            return Setting<Native>(e, c.Loop, data, write);
        case 8:
            return Setting<Native>(e, c.Nearest, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::MaterialParameterDriversComponent): {
    using Native = MaterialParameterDriversComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field / 100 == 1)
    {
        if (field < 104)
            return SettingList<Native>(e, c.Bindings, field % 100, data, index);
        if (size_t(index) >= c.Bindings.size())
            return false;
        auto& item = c.Bindings[index];
        switch (field)
        {
            case 104:
                return Setting<Native>(e, item.Parameter, data, write);
            case 105:
                return Setting<Native>(e, item.SourceEntity, data, write);
            case 106:
                return Setting<Native>(e, item.Quantity, data, write);
            default:
                return false;
        }
    }
    switch (field)
    {
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::UIScreenComponent): {
    using Native = UIScreenComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.UI, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::UIWorldComponent): {
    using Native = UIWorldComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.UI, data, write);
        case 2:
            return Setting<Native>(e, c.WorldSize, data, write);
        case 3:
            return Setting<Native>(e, c.DoubleSided, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::AnimatorComponent): {
    using Native = AnimatorComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field / 100 == 8)
    {
        const size_t parent = unsigned(index) >> 21;
        const size_t child  = (index >> 11) & 1023;
        index &= 2047;
        if (parent >= c.Retargets.size())
            return false;
        auto& entry = c.Retargets[parent];
        if (child >= entry.Tracks.size())
            return false;
        auto& list = entry.Tracks[child].Windows;
        if (field < 804)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 804:
                return Setting<Native>(e, list[index].Start, data, write);
            case 805:
                return Setting<Native>(e, list[index].End, data, write);
            case 806:
                return Setting<Native>(e, list[index].ToePivot, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 7)
    {
        const size_t parent = unsigned(index) >> 21;
        const size_t child  = (index >> 11) & 1023;
        index &= 2047;
        if (parent >= c.Retargets.size())
            return false;
        auto& entry = c.Retargets[parent];
        auto& list  = entry.Tracks;
        if (field < 704)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 704:
                return Setting<Native>(e, list[index].Foot, data, write);
            case 705:
                return Setting<Native>(e, list[index].Heel, data, write);
            case 706:
                return Setting<Native>(e, list[index].Toe, data, write);
            default:
                return false;
        }
    }
    if (field >= 80 && field <= 83)
    {
        auto& entries = c.Parameters;
        if (field == 80)
            return NamedSettings<Native>(e, entries, data, write);
        if (size_t(index) >= entries.size())
            return false;
        auto it = std::next(entries.begin(), index);
        if (field == 81)
            *static_cast<ScriptText*>(data) = {it->first.data(), int(it->first.size()), 0};
        else if (field == 82)
            return Setting<Native>(e, it->second, data, write);
        else
            EditSettings<Native>(e, [&](auto&) { entries.erase(it); });
        return true;
    }
    if (field >= 60 && field < 80)
    {
        if (!scene.PrepareAnimator(e) || !c.Player)
            return false;
        auto& player = *c.Player;
        if (field == 60)
            return player.SetLayerWeight(index, *static_cast<float*>(data));
        if (field == 61)
        {
            *static_cast<int*>(data) = int(player.GetLayers().size());
            return true;
        }
        if (field == 62 || field == 63)
        {
            if (size_t(index) >= player.GetLayers().size())
                return false;
            const auto& layer = player.GetLayers()[index];
            if (field == 62)
                *static_cast<uint32_t*>(data) = layer.State;
            else
                *static_cast<double*>(data) = layer.Time;
            return true;
        }
        if (field == 64 || field == 65)
        {
            struct PlayState
            {
                double   Time, Fade;
                uint32_t State;
            };
            auto& args = *static_cast<PlayState*>(data);
            return field == 64 ? player.Play(index, args.State, args.Time) :
                                 player.CrossFade(index, args.State, args.Fade, args.Time);
        }
        auto&             text = *static_cast<ScriptText*>(data);
        const std::string name(text.Bytes, text.Length);
        switch (field)
        {
            case 66:
                return player.SetFloat(name, text.Weight);
            case 67:
                return player.SetBool(name, text.Weight != 0);
            case 68:
                return player.SetTrigger(name);
            case 69:
                return player.ResetTrigger(name);
            case 70: {
                auto parameter = player.GetParameter(name);
                if (!parameter)
                    return false;
                text.Number = *parameter;
                return true;
            }
            case 71:
                return player.SetInt(name, int(text.Number));
            case 72:
                return player.SetShapeKeyWeight(name, text.Weight);
            case 73:
                return player.AddShapeKeyWeight(name, text.Weight);
            case 74:
                return player.ClearShapeKeyOverride(name);
            default:
                return false;
        }
    }
    if (field / 100 == 1)
    {
        if (field < 104)
            return SettingList<Native>(e, c.Retargets, field % 100, data, index);
        if (size_t(index) >= c.Retargets.size())
            return false;
        auto& item = c.Retargets[index];
        switch (field)
        {
            case 104:
                return Setting<Native>(e, item.Clip, data, write);
            case 105:
                return Setting<Native>(e, item.RootJoint, data, write);
            case 106:
                return Setting<Native>(e, item.RootTranslationScale, data, write);
            case 107:
                return Setting<Native>(e, item.Edited, data, write);
            case 108:
                return Setting<Native>(e, item.Analysis.HeightBand, data, write);
            case 109:
                return Setting<Native>(e, item.Analysis.VerticalSpeed, data, write);
            case 110:
                return Setting<Native>(e, item.Analysis.MinimumDuration, data, write);
            case 111:
                return Setting<Native>(e, item.Analysis.MergeGap, data, write);
            case 112:
                return Setting<Native>(e, item.Analysis.SampleRate, data, write);

            default:
                return false;
        }
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Skeleton, data, write);
        case 2:
            return Setting<Native>(e, c.Controller, data, write);
        case 3:
            return Setting<Native>(e, c.ApplyRootMotion, data, write);
        case 4:
            return Setting<Native>(e, c.Speed, data, write);
        case 5:
            return Setting<Native>(e, c.ClockSource, data, write);
        case 6:
            return Setting<Native>(e, c.ClockEntity, data, write);
        case 7:
            return Setting<Native>(e, c.RetargetProfile, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::TimelinePlayerComponent): {
    using Native = TimelinePlayerComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field >= 80 && field <= 83)
    {
        auto& entries = c.Bindings;
        if (field == 80)
            return NamedSettings<Native>(e, entries, data, write);
        if (size_t(index) >= entries.size())
            return false;
        auto it = std::next(entries.begin(), index);
        if (field == 81)
            *static_cast<ScriptText*>(data) = {it->first.data(), int(it->first.size()), 0};
        else if (field == 82)
            return Setting<Native>(e, it->second, data, write);
        else
            EditSettings<Native>(e, [&](auto&) { entries.erase(it); });
        return true;
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Timeline, data, write);
        case 2:
            return Setting<Native>(e, c.PlayOnStart, data, write);
        case 3:
            return Setting<Native>(e, c.Loop, data, write);
        case 4:
            return Setting<Native>(e, c.Speed, data, write);
        case 5:
            return Setting<Native>(e, c.WrapMode, data, write);
        case 6:
            return Setting<Native>(e, c.ClockSource, data, write);
        case 7:
            return Setting<Native>(e, c.AudioClockTrack, data, write);
        case 8:
            return Setting<Native>(e, c.AudioOffset, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::RigidBodyComponent): {
    using Native = RigidBodyComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.AutoMass, data, write);
        case 2:
            return Setting<Native>(e, c.CenterOfMassOffset, data, write);
        case 3:
            return Setting<Native>(e, c.ContinuousDetection, data, write);
        case 4:
            return Setting<Native>(e, c.Interpolation, data, write);
        case 5:
            return Setting<Native>(e, c.InitialLinearVelocity, data, write);
        case 6:
            return Setting<Native>(e, c.InitialAngularVelocity, data, write);
        case 7:
            return Setting<Native>(e, c.StartAwake, data, write);
        case 8:
            return Setting<Native>(e, c.AffectedByWind, data, write);
        case 9:
            return Setting<Native>(e, c.WindArea, data, write);
        case 10:
            return Setting<Native>(e, c.DragCoefficient, data, write);
        case 11:
            return Setting<Native>(e, c.AirDensity, data, write);
        case 12:
            return Setting<Native>(e, c.Layer, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::BoxColliderComponent): {
    using Native = BoxColliderComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    return ColliderSettings<Native>(e, c, field, data, write, index);
}
case uint32_t(Scripting::ComponentType::SphereColliderComponent): {
    using Native = SphereColliderComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    return ColliderSettings<Native>(e, c, field, data, write, index);
}
case uint32_t(Scripting::ComponentType::MeshColliderComponent): {
    using Native = MeshColliderComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field >= 100 && field < 104)
        return SettingList<Native>(e, c.Shape.Points, field % 100, data, index);
    if (field == 104)
        return size_t(index) < c.Shape.Points.size() && Setting<Native>(e, c.Shape.Points[index], data, write);
    if (field == 105)
    {
        if (!c.Shape.Points.empty())
            EditSettings<Native>(e, [&](auto& collider) { collider.Shape.Points.clear(); });
        return true;
    }
    return ColliderSettings<Native>(e, c, field, data, write, index);
}
case uint32_t(Scripting::ComponentType::CapsuleColliderComponent): {
    using Native = CapsuleColliderComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    return ColliderSettings<Native>(e, c, field, data, write, index);
}
case uint32_t(Scripting::ComponentType::SpringBoneComponent): {
    using Native = SpringBoneComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field / 100 == 7)
    {
        const size_t parent = unsigned(index) >> 21;
        const size_t child  = (index >> 11) & 1023;
        index &= 2047;
        if (parent >= c.Chains.size())
            return false;
        auto&          entry    = c.Chains[parent];
        TimelineCurve* curves[] = {&entry.StiffnessCurve,
                                   &entry.DragCurve,
                                   &entry.GravityPowerCurve,
                                   &entry.GravityDirectionCurve,
                                   &entry.HitRadiusCurve,
                                   &entry.RotationAxisCurve,
                                   &entry.AngleLimitCurve};
        if (child >= 7)
            return false;
        auto& list = curves[child]->Keys;
        if (field < 704)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 704:
                return Setting<Native>(e, list[index].Time, data, write);
            case 705:
                return Setting<Native>(e, list[index].Value, data, write);
            case 706:
                return Setting<Native>(e, list[index].InTangent, data, write);
            case 707:
                return Setting<Native>(e, list[index].OutTangent, data, write);
            case 708:
                return Setting<Native>(e, list[index].Interpolation, data, write);
            case 709:
                return Setting<Native>(e, list[index].Sprite, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 4)
    {
        const size_t parent = unsigned(index) >> 16;
        if (parent >= c.Chains.size())
            return false;
        auto& list = c.Chains[parent].ExcludedBones;
        index &= 65535;
        if (field < 404)
            return SettingList<Native>(e, list, field % 100, data, index, true);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 404:
                return Setting<Native>(e, list[index], data, write, true);
            default:
                return false;
        }
    }
    if (field / 100 == 1)
    {
        if (field < 104)
            return SettingList<Native>(e, c.Chains, field % 100, data, index, true);
        if (size_t(index) >= c.Chains.size())
            return false;
        auto& item = c.Chains[index];
        switch (field)
        {
            case 104:
                return Setting<Native>(e, item.RootBone, data, write, true);
            case 105:
                return Setting<Native>(e, item.EndBone, data, write, true);
            case 106:
                return Setting<Native>(e, item.EndExtension, data, write, true);
            case 107:
                return Setting<Native>(e, item.Stiffness, data, write);
            case 108:
                return Setting<Native>(e, item.Drag, data, write);
            case 109:
                return Setting<Native>(e, item.GravityPower, data, write);
            case 110:
                return Setting<Native>(e, item.HitRadius, data, write);
            case 111:
                return Setting<Native>(e, item.GravityDirection, data, write);
            case 112:
                return Setting<Native>(e, item.RotationAxis, data, write);
            case 113:
                return Setting<Native>(e, item.AngleLimit, data, write);
            case 114:
                return Setting<Native>(e, item.StiffnessMultiplier, data, write);
            case 115:
                return Setting<Native>(e, item.DragMultiplier, data, write);
            case 116:
                return Setting<Native>(e, item.GravityMultiplier, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 2)
    {
        if (field < 204)
            return SettingList<Native>(e, c.ColliderGroups, field % 100, data, index);
        if (size_t(index) >= c.ColliderGroups.size())
            return false;
        auto& item = c.ColliderGroups[index];
        switch (field)
        {
            case 204:
                return Setting<Native>(e, item, data, write);
            default:
                return false;
        }
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Center, data, write);
        case 2:
            return Setting<Native>(e, c.SubstepRate, data, write);
        case 3:
            return Setting<Native>(e, c.MaxSubsteps, data, write);
        case 4:
            return Setting<Native>(e, c.TeleportDistance, data, write);
        case 5:
            return Setting<Native>(e, c.TeleportRotation, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::ClothComponent): {
    using Native = ClothComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field / 100 == 1)
    {
        if (field < 104)
            return SettingList<Native>(e, c.ColliderGroups, field % 100, data, index);
        if (size_t(index) >= c.ColliderGroups.size())
            return false;
        auto& item = c.ColliderGroups[index];
        switch (field)
        {
            case 104:
                return Setting<Native>(e, item, data, write);
            default:
                return false;
        }
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Asset, data, write, true);
        case 2:
            return Setting<Native>(e, c.Section, data, write, true);
        case 3:
            return Setting<Native>(e, c.SubstepRate, data, write);
        case 4:
            return Setting<Native>(e, c.MaxSubsteps, data, write);
        case 5:
            return Setting<Native>(e, c.Iterations, data, write);
        case 6:
            return Setting<Native>(e, c.TetherScale, data, write);
        case 7:
            return Setting<Native>(e, c.ParticleMass, data, write);
        case 8:
            return Setting<Native>(e, c.AreaDensity, data, write);
        case 9:
            return Setting<Native>(e, c.Lift, data, write);
        case 10:
            return Setting<Native>(e, c.Drag, data, write);
        case 11:
            return Setting<Native>(e, c.Center, data, write);
        case 12:
            return Setting<Native>(e, c.LinearInertiaLimit, data, write);
        case 13:
            return Setting<Native>(e, c.AngularInertiaLimit, data, write);
        case 14:
            return Setting<Native>(e, c.TeleportDistance, data, write);
        case 15:
            return Setting<Native>(e, c.TeleportRotation, data, write);
        case 16:
            return Setting<Native>(e, c.Thickness, data, write);
        case 17:
            return Setting<Native>(e, c.GroundPlane, data, write);
        case 18:
            return Setting<Native>(e, c.GroundHeight, data, write);
        case 19:
            return Setting<Native>(e, c.DisableDistance, data, write);
        case 20:
            return Setting<Native>(e, c.SimulateWhenNotVisible, data, write);
        case 21:
            return Setting<Native>(e, c.MaxDistanceScale, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::RagdollComponent): {
    using Native = RagdollComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field / 100 == 1)
    {
        if (field < 104)
            return SettingList<Native>(e, c.Bodies, field % 100, data, index);
        if (size_t(index) >= c.Bodies.size())
            return false;
        auto& item = c.Bodies[index];
        switch (field)
        {
            case 104:
                return Setting<Native>(e, item.Bone, data, write);
            case 105:
                return Setting<Native>(e, item.BlendWeight, data, write);
            case 106:
                return Setting<Native>(e, item.DriveDamping, data, write);
            case 107:
                return Setting<Native>(e, item.DriveStrength, data, write);
            default:
                return false;
        }
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Asset, data, write);
        case 2:
            return Setting<Native>(e, c.ImpactThreshold, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::VehicleComponent): {
    using Native = VehicleComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field == 51)
    {
        const size_t wheel  = unsigned(index) >> 16;
        const size_t sample = index & 65535;
        if (wheel >= c.Wheels.size() || sample >= 6)
            return false;
        return Setting<Native>(e, c.Wheels[wheel].FrictionVsSlip[sample], data, write);
    }
    if (field / 100 == 9)
    {
        auto& list = c.TorqueCurve.Keys;
        if (field < 904)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 904:
                return Setting<Native>(e, list[index].Time, data, write);
            case 905:
                return Setting<Native>(e, list[index].Value, data, write);
            case 906:
                return Setting<Native>(e, list[index].InTangent, data, write);
            case 907:
                return Setting<Native>(e, list[index].OutTangent, data, write);
            case 908:
                return Setting<Native>(e, list[index].Interpolation, data, write);
            case 909:
                return Setting<Native>(e, list[index].Sprite, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 4)
    {
        const size_t parent = unsigned(index) >> 16;
        if (parent >= c.Wheels.size())
            return false;
        auto& list = c.Wheels[parent].MaterialFriction;
        index &= 65535;
        if (field < 404)
            return SettingList<Native>(e, list, field % 100, data, index);
        if (size_t(index) >= list.size())
            return false;
        switch (field)
        {
            case 404:
                return Setting<Native>(e, list[index].Material, data, write);
            case 405:
                return Setting<Native>(e, list[index].Multiplier, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 1)
    {
        if (field < 104)
            return SettingList<Native>(e, c.Wheels, field % 100, data, index);
        if (size_t(index) >= c.Wheels.size())
            return false;
        auto& item = c.Wheels[index];
        switch (field)
        {
            case 104:
                return Setting<Native>(e, item.Visual, data, write);
            case 105:
                return Setting<Native>(e, item.Axle, data, write);
            case 106:
                return Setting<Native>(e, item.AttachPosition, data, write);
            case 107:
                return Setting<Native>(e, item.SuspensionDirection, data, write);
            case 108:
                return Setting<Native>(e, item.Radius, data, write);
            case 109:
                return Setting<Native>(e, item.Width, data, write);
            case 110:
                return Setting<Native>(e, item.Mass, data, write);
            case 111:
                return Setting<Native>(e, item.MomentOfInertia, data, write);
            case 112:
                return Setting<Native>(e, item.SuspensionTravel, data, write);
            case 113:
                return Setting<Native>(e, item.SpringStiffness, data, write);
            case 114:
                return Setting<Native>(e, item.SpringDamping, data, write);
            case 115:
                return Setting<Native>(e, item.LongitudinalStiffness, data, write);
            case 116:
                return Setting<Native>(e, item.LateralStiffness, data, write);
            case 117:
                return Setting<Native>(e, item.BrakeTorque, data, write);
            case 118:
                return Setting<Native>(e, item.HandbrakeTorque, data, write);
            case 119:
                return Setting<Native>(e, item.MaxSteerAngle, data, write);
            case 120:
                return Setting<Native>(e, item.Driven, data, write);
            case 121:
                return Setting<Native>(e, item.TorqueSplit, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 2)
    {
        if (field < 204)
            return SettingList<Native>(e, c.AntiRollBars, field % 100, data, index);
        if (size_t(index) >= c.AntiRollBars.size())
            return false;
        auto& item = c.AntiRollBars[index];
        switch (field)
        {
            case 204:
                if (write && (*static_cast<uint32_t*>(data) >= c.Wheels.size() ||
                              *static_cast<uint32_t*>(data) == item.WheelB))
                    return false;
                return Setting<Native>(e, item.WheelA, data, write);
            case 205:
                if (write && (*static_cast<uint32_t*>(data) >= c.Wheels.size() ||
                              *static_cast<uint32_t*>(data) == item.WheelA))
                    return false;
                return Setting<Native>(e, item.WheelB, data, write);
            case 206:
                return Setting<Native>(e, item.Stiffness, data, write);
            default:
                return false;
        }
    }
    if (field / 100 == 3)
    {
        if (field < 304)
            return SettingList<Native>(e, c.GearRatios, field % 100, data, index);
        if (size_t(index) >= c.GearRatios.size())
            return false;
        auto& item = c.GearRatios[index];
        switch (field)
        {
            case 304:
                return Setting<Native>(e, item, data, write);
            default:
                return false;
        }
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.DriveModel, data, write);
        case 2:
            return Setting<Native>(e, c.DirectDriveTorque, data, write);
        case 3:
            return Setting<Native>(e, c.Ackermann, data, write);
        case 4:
            return Setting<Native>(e, c.MaxTorque, data, write);
        case 5:
            return Setting<Native>(e, c.MaxRpm, data, write);
        case 6:
            return Setting<Native>(e, c.IdleRpm, data, write);
        case 7:
            return Setting<Native>(e, c.EngineMomentOfInertia, data, write);
        case 8:
            return Setting<Native>(e, c.EngineDamping, data, write);
        case 9:
            return Setting<Native>(e, c.ReverseRatio, data, write);
        case 10:
            return Setting<Native>(e, c.FinalDrive, data, write);
        case 11:
            return Setting<Native>(e, c.SwitchTime, data, write);
        case 12:
            return Setting<Native>(e, c.UpShiftRatio, data, write);
        case 13:
            return Setting<Native>(e, c.DownShiftRatio, data, write);
        case 14:
            return Setting<Native>(e, c.ClutchStrength, data, write);
        case 15:
            return Setting<Native>(e, c.Differential, data, write);
        case 16:
            return Setting<Native>(e, c.TorqueBias, data, write);
        case 17:
            return Setting<Native>(e, c.RoadQuery, data, write);
        case 18:
            return Setting<Native>(e, c.RoadLayerMask, data, write);
        case 19:
            return Setting<Native>(e, c.LowSpeedSubsteps, data, write);
        case 20:
            return Setting<Native>(e, c.HighSpeedSubsteps, data, write);
        case 21:
            return Setting<Native>(e, c.SubstepSpeedThreshold, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::ParticleSystemComponent): {
    using Native = ParticleSystemComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field == 53)
        return Setting<Native>(e, c.Lighting, data, write);
    if (field == 50)
    {
        auto& seed = *static_cast<int64_t*>(data);
        if (!write)
            seed = c.SeedOverride ? int64_t(*c.SeedOverride) : -1;
        else
        {
            std::optional<uint32_t> next;
            if (seed >= 0)
                next = uint32_t(seed);
            if (next != c.SeedOverride)
                EditSettings<Native>(e, [&](auto& component) { component.SeedOverride = next; });
        }
        return true;
    }
    if (field == 51)
    {
        auto& enabled = *static_cast<bool*>(data);
        if (!write)
            enabled = c.FixedBounds.has_value();
        else if (enabled != c.FixedBounds.has_value())
            EditSettings<Native>(e, [&](auto& component) {
                if (enabled)
                    component.FixedBounds = Bounds {glm::vec3(-1), glm::vec3(1)};
                else
                    component.FixedBounds.reset();
            });
        return true;
    }
    if (field == 52)
    {
        Bounds bounds = c.FixedBounds.value_or(Bounds {});
        if (!write)
            std::memcpy(data, &bounds, sizeof(bounds));
        else
        {
            std::memcpy(&bounds, data, sizeof(bounds));
            if (!bounds.IsValid())
                return false;
            if (!c.FixedBounds || c.FixedBounds->Min != bounds.Min || c.FixedBounds->Max != bounds.Max)
                EditSettings<Native>(e, [&](auto& component) { component.FixedBounds = bounds; });
        }
        return true;
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.System, data, write);
        case 2:
            return Setting<Native>(e, c.AutoActivate, data, write);
        case 3:
            return Setting<Native>(e, c.Loop, data, write);
        case 4:
            return Setting<Native>(e, c.Prewarm, data, write);
        case 5:
            return Setting<Native>(e, c.RandomSeed, data, write);
        case 6:
            return Setting<Native>(e, c.TimeScale, data, write);
        case 7:
            return Setting<Native>(e, c.FieldLayer, data, write);
        case 8:
            return Setting<Native>(e, c.KillUnderCover, data, write);
        case 9:
            return Setting<Native>(e, c.CollisionMask, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::AudioSourceComponent): {
    using Native = AudioSourceComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field == 50)
    {
        auto& kind = *static_cast<AudioSourceKind*>(data);
        if (!write)
            kind = c.GetSourceKind();
        else if (kind != c.GetSourceKind())
        {
            scene.StopAudioSource(e);
            EditSettings<Native>(e, [&](auto& component) { component.Kind = kind; });
        }
        return true;
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Clip, data, write);
        case 2:
            return Setting<Native>(e, c.Event, data, write);
        case 3:
            return Setting<Native>(e, c.AttenuationAsset, data, write);
        case 4:
            return Setting<Native>(e, c.Priority, data, write);
        case 5:
            return Setting<Native>(e, c.ConcurrencyGroup, data, write);
        case 6:
            return Setting<Native>(e, c.PlayOnStart, data, write);
        case 7:
            return Setting<Native>(e, c.Spatial, data, write);
        case 8:
            return Setting<Native>(e, c.Pan, data, write);
        case 9:
            return Setting<Native>(e, c.ReverbZoneSend, data, write);
        case 10:
            return Setting<Native>(e, c.PinToCenter, data, write);
        case 11:
            return Setting<Native>(e, c.LfeSendDb, data, write);
        case 12:
            return Setting<Native>(e, c.Attenuation, data, write);
        case 13:
            return Setting<Native>(e, c.MinDistance, data, write);
        case 14:
            return Setting<Native>(e, c.MaxDistance, data, write);
        case 15:
            return Setting<Native>(e, c.Rolloff, data, write);
        case 16:
            return Setting<Native>(e, c.DopplerFactor, data, write);
        case 17:
            return Setting<Native>(e, c.ConeInnerAngle, data, write);
        case 18:
            return Setting<Native>(e, c.ConeOuterAngle, data, write);
        case 19:
            return Setting<Native>(e, c.ConeOuterGain, data, write);
        case 20:
            return Setting<Native>(e, c.Shape.Type, data, write);
        case 21:
            return Setting<Native>(e, c.Shape.Radius, data, write);
        case 22:
            return Setting<Native>(e, c.Shape.HalfExtents, data, write);
        case 23:
            return Setting<Native>(e, c.Shape.Length, data, write);
        case 24:
            return Setting<Native>(e, c.Generator.Channels, data, write);
        case 25:
            return Setting<Native>(e, c.Generator.SampleRate, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::MusicSetPlayerComponent): {
    using Native = MusicSetPlayerComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& c = e.GetComponent<Native>();
    if (field >= 80 && field <= 83)
    {
        auto& entries = c.Parameters;
        if (field == 80)
            return NamedSettings<Native>(e, entries, data, write);
        if (size_t(index) >= entries.size())
            return false;
        auto it = std::next(entries.begin(), index);
        if (field == 81)
            *static_cast<ScriptText*>(data) = {it->first.data(), int(it->first.size()), 0};
        else if (field == 82)
            return Setting<Native>(e, it->second, data, write);
        else
            EditSettings<Native>(e, [&](auto&) { entries.erase(it); });
        return true;
    }
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Asset, data, write);
        case 2:
            return Setting<Native>(e, c.BusOverride, data, write);
        case 3:
            return Setting<Native>(e, c.InitialState, data, write);
        case 4:
            return Setting<Native>(e, c.PlayOnStart, data, write);
        default:
            return false;
    }
}
case uint32_t(Scripting::ComponentType::ForceFieldComponent): {
    using Native = ForceFieldComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& curve = e.GetComponent<Native>().FalloffCurve;
    return field == 1 && size_t(index) < curve.size() && Setting<Native>(e, curve[index], data, write);
}
