void RegisterPhysics2DEditors(ComponentRegistry& registry)
{
    RegisterPhysics2D(registry);
    ForPhysics2D([&](auto* type) {
        using T     = std::remove_pointer_t<decltype(type)>;
        auto& entry = *registry.Find(typeid(T));
        entry.Icon  = ICON_FA_ATOM;
        entry.Draw  = [](Entity entity, ComponentUI& ui) {
            T    component = entity.GetComponent<T>();
            bool changed   = false;
            auto vector    = [](const char* label, glm::vec2& value) {
                if (!PropertyGrid::Row(label))
                    return false;
                ImGui::PushID(label);
                bool result = ImGui::DragFloat2("##value", &value.x, .01f);
                ImGui::PopID();
                return result;
            };
            PropertyGrid::Begin("Physics 2D", 160);
            component.Fields([&](const char* label, auto& value) {
                using U = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<U, bool>)
                    changed |= PropertyGrid::Checkbox(label, value);
                else if constexpr (std::is_same_v<U, float>)
                    changed |= PropertyGrid::Float(label, value, .01f);
                else if constexpr (std::is_same_v<U, glm::vec2>)
                    changed |= vector(label, value);
                else if constexpr (std::is_same_v<U, int>)
                {
                    auto layer = uint32_t(value);
                    if (LayerCombo(label, layer))
                    {
                        changed = true;
                        value   = int(layer);
                    }
                }
                else if constexpr (std::is_same_v<U, uint64_t>)
                {
                    if (PropertyGrid::Row(label))
                        changed |= EntityCombo(
                            label,
                            value,
                            ui.GetScene(),
                            [](Entity e) { return e.HasComponent<RigidBody2DComponent>(); },
                            "World",
                            "  (no 2D body)");
                }
                else if constexpr (std::is_enum_v<U>)
                {
                    const char* interpolation[] = {"None", "Interpolate"};
                    const char* bodies[]        = {"Static", "Kinematic", "Dynamic"};
                    const char* modes[]         = {"Average", "Minimum", "Multiply", "Maximum"};
                    const char* joints[]        = {"Distance", "Hinge", "Slider", "Wheel", "Weld", "Target"};
                    int         index           = int(value);
                    if (PropertyGrid::Combo(label,
                                            std::is_same_v<U, PhysicsInterpolation> ? interpolation :
                                            std::is_same_v<U, BodyType2D>           ? bodies :
                                            std::is_same_v<U, JointType2D>          ? joints :
                                                                                      modes,
                                            std::is_same_v<U, PhysicsInterpolation> ? 2 :
                                            std::is_same_v<U, BodyType2D>           ? 3 :
                                            std::is_same_v<U, JointType2D>          ? 6 :
                                                                                      4,
                                            index))
                    {
                        value   = U(index);
                        changed = true;
                    }
                }
                else
                {
                    for (size_t i = 0; i < value.size(); ++i)
                        changed |= vector(("Point " + std::to_string(i + 1)).c_str(), value[i]);
                    if (PropertyGrid::Row("Points"))
                    {
                        if (ImGui::SmallButton("Add point"))
                        {
                            value.push_back(value.empty() ? glm::vec2 {} : value.back() + glm::vec2(1, 0));
                            changed = true;
                        }
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Remove last") && !value.empty())
                        {
                            value.pop_back();
                            changed = true;
                        }
                    }
                }
            });
            if constexpr (std::is_same_v<T, BoxCollider2DComponent> || std::is_same_v<T, PolygonCollider2DComponent>)
            {
                if (PropertyGrid::Row("Shape") && ImGui::Button("Fit to sprite"))
                {
                    if (ui.GetAssets() && FitSprite2D(entity, *ui.GetAssets(), component))
                        changed = true;
                    else
                        CORE_WARN("Fit to sprite needs a loaded sprite with visible pixels on {}",
                                  uint64_t(entity.GetUUID()));
                }
            }
            PropertyGrid::End();
            if (changed)
                entity.SetComponent(component);
        };
    });
}
