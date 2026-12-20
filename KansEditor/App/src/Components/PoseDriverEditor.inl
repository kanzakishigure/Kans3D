void DrawPoseCones(DebugDraw& lines, Scene& scene, Entity root)
{
    auto* s = ModelSkeleton(root);
    if (!s)
        return;
    auto&         c     = root.GetComponent<PoseDriverComponent>();
    auto          skin  = scene.GetSkinningPose(root);
    auto          world = scene.GetWorldTransform(root);
    AnimationPose rest;
    RestPose(*s, rest);
    BuildModelPose(*s, rest);
    auto model = [&](int j) {
        return skin && skin->Palette.size() > size_t(j) ? skin->Palette[j] * glm::inverse(s->Joints[j].InverseBind) :
                                                          rest.Model[j];
    };
    auto  color = [](ImVec4 v) { return glm::vec4(v.x, v.y, v.z, v.w); };
    auto& theme = EditorTheme::Colors();
    for (size_t k = 0; k < c.Drivers.size(); k++)
    {
        auto& d = c.Drivers[k];
        for (size_t j = 0; j < d.Inputs.size(); j++)
        {
            auto& i = d.Inputs[j];
            int   b = s->FindJoint(i.Joint);
            if (i.Kind != PoseSource::Swing || b < 0 || glm::length(i.Axis) < 1e-6f)
                continue;
            auto parent = s->Joints[b].Parent;
            auto frame =
                glm::mat3(world) * (parent < 0 ? glm::mat3(1) : glm::mat3(model(parent))) * glm::mat3_cast(i.Reference);
            auto  origin = glm::vec3(world * model(b)[3]);
            auto  axis   = glm::normalize(i.Axis);
            float length = std::max(.15f, glm::length(s->Joints[b].RestLocal.Translation) * .55f);
            auto  side =
                glm::normalize(glm::cross(axis, std::abs(axis.z) < .9f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0)));
            auto point = [&](glm::vec3 v) { return origin + frame * v * length; };
            for (auto& p : d.Samples)
                if (j < p.Inputs.size())
                {
                    float angle = glm::radians(p.Inputs[j].x);
                    auto  ring  = [&](int l) {
                        return point(axis * std::cos(angle) +
                                     (glm::angleAxis(float(l) * glm::radians(7.5f), axis) * side) * std::sin(angle));
                    };
                    for (int l = 0; l < 48; l++)
                    {
                        lines.Line(ring(l), ring(l + 1), color(theme.TextDim), DebugDepth::Overlay);
                        if (l % 12 == 0)
                            lines.Line(origin, ring(l), color(theme.TextDim), DebugDepth::Overlay);
                    }
                    lines.Sphere(ring(0), length * .035f, color(theme.Accent), DebugDepth::Overlay);
                }
            if (k < c.Live.size() && j < c.Live[k].Directions.size())
                lines.Cross(point(c.Live[k].Directions[j]), length * .09f, color(theme.Warning), DebugDepth::Overlay);
        }
    }
}
void DrawPoseDrivers(Entity entity, ComponentUI& ui)
{
    auto& c          = entity.GetComponent<PoseDriverComponent>();
    auto  edited     = c;
    auto* s          = ModelSkeleton(entity);
    bool  changed    = false;
    auto* animator   = entity.HasComponent<AnimatorComponent>() ? &entity.GetComponent<AnimatorComponent>() : nullptr;
    auto* controller = animator ? (animator->InlineController ? &*animator->InlineController :
                                   animator->ControllerSource ? &animator->ControllerSource->GetData() :
                                                                nullptr) :
                                  nullptr;
    auto& warning    = c.EditWarning.empty() ? c.Warning : c.EditWarning;
    if (!warning.empty())
    {
        auto start = ImGui::GetCursorScreenPos();
        auto tint  = EditorTheme::Colors().Warning;
        ImGui::GetWindowDrawList()->AddRectFilled(
            start,
            {start.x + ImGui::GetContentRegionAvail().x, start.y + ImGui::GetFrameHeight()},
            ImGui::ColorConvertFloat4ToU32({tint.x, tint.y, tint.z, .12f}));
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(tint, "%s", warning.c_str());
    }
    auto pick = [&](const char* label, std::string& value, std::vector<std::string> names) {
        if (names.empty())
        {
            changed |= PropertyGrid::InputText(label, value);
            return;
        }
        ImGui::PushID(label);
        if (PropertyGrid::Row(label) && ImGui::BeginCombo("##picker", value.c_str()))
        {
            for (auto& n : names)
                if (ImGui::Selectable(n.c_str(), n == value))
                {
                    value   = n;
                    changed = true;
                }
            ImGui::EndCombo();
        }
        ImGui::PopID();
    };
    std::vector<std::string> parameters, shapes, materials;
    if (controller)
        for (auto& p : controller->Parameters)
            parameters.push_back(p.Name);
    if (s)
        for (auto& key : s->ShapeKeys)
            shapes.push_back(key.Name);
    if (entity.HasComponent<MaterialParameterDriversComponent>())
        for (auto& b : entity.GetComponent<MaterialParameterDriversComponent>().Bindings)
            materials.push_back(b.Parameter);
    auto combo = [&](const char* label, auto& value, auto& names) {
        int n = int(value);
        if (PropertyGrid::Combo(label, names, int(std::size(names)), n))
        {
            value   = static_cast<std::decay_t<decltype(value)>>(n);
            changed = true;
        }
    };
    int remove = -1;
    for (int index = 0; index < int(edited.Drivers.size()); index++)
    {
        ImGui::PushID(index);
        auto& d    = edited.Drivers[index];
        auto* live = size_t(index) < c.Live.size() ? &c.Live[index] : nullptr;
        if (EntryHeader(d.Name, index, remove))
        {
            changed |= PropertyGrid::InputText("Driver", d.Name);
            const char* solvers[] = {"Gaussian", "Polyharmonic", "Curve"};
            combo("Solver", d.Solver, solvers);
            if (d.Solver == PoseSolver::Gaussian)
                changed |= PropertyGrid::Float("Radius", d.Radius, .01f, .0001f, 10000);
            auto entries = [&](const char* title, auto& items, auto name, auto draw, auto erase) {
                if (!PropertyGrid::BeginGroup(title))
                    return;
                ImGui::PushID(title);
                int del = -1;
                for (int j = 0; j < int(items.size()); j++)
                {
                    ImGui::PushID(j);
                    if (EntryHeader(name(items[j]), j, del))
                    {
                        draw(items[j], size_t(j));
                        PropertyGrid::EndGroup();
                    }
                    ImGui::PopID();
                }
                if (del >= 0)
                {
                    items.erase(items.begin() + del);
                    erase(size_t(del));
                    changed = true;
                }
                if (PropertyGrid::Row("") && ImGui::SmallButton(ICON_FA_PLUS " Add"))
                {
                    items.emplace_back();
                    changed = true;
                }
                ImGui::PopID();
                PropertyGrid::EndGroup();
            };
            entries(
                "Inputs",
                d.Inputs,
                [](auto& i) { return i.Joint; },
                [&](PoseInput& i, size_t j) {
                    const char* kinds[] = {
                        "Swing", "Twist", "Rotation", "Distance", "Translation", "Parameter", "Channel"};
                    combo("Source", i.Kind, kinds);
                    if (i.Kind == PoseSource::Parameter)
                        pick("Parameter", i.Joint, parameters);
                    else if (i.Kind == PoseSource::Channel)
                    {
                        std::vector<std::string> names, channels;
                        for (auto& source : edited.Drivers)
                        {
                            names.push_back(source.Name);
                            if (source.Name == i.Driver)
                                for (auto& o : source.Outputs)
                                    channels.push_back(o.Name);
                        }
                        pick("Driver", i.Driver, names);
                        pick("Channel", i.Joint, channels);
                    }
                    else
                    {
                        if (i.Kind == PoseSource::Distance)
                        {
                            changed |= EntityField("Entity A", i.EntityA, ui.GetScene());
                            changed |= EntityField("Entity B", i.EntityB, ui.GetScene());
                            if (!i.EntityB)
                                changed |= JointCombo("Joint B", i.Other, s);
                        }
                        else
                        {
                            changed |= PropertyGrid::Vec3("Axis", i.Axis);
                            if (i.Kind != PoseSource::Translation)
                            {
                                auto angles = glm::degrees(glm::eulerAngles(i.Reference));
                                if (PropertyGrid::Vec3("Reference (deg)", angles))
                                {
                                    i.Reference = glm::quat(glm::radians(angles));
                                    changed     = true;
                                }
                            }
                        }
                        if (!i.EntityA || i.Kind != PoseSource::Distance)
                            changed |= JointCombo("Joint", i.Joint, s);
                    }
                    changed |= PropertyGrid::Float("Scale", i.Scale, .01f, .0001f, 10000);
                    changed |= PropertyGrid::Float("Weight", i.Weight, .01f, 0, 1000);
                    if (live && j < live->Inputs.size())
                    {
                        auto v = live->Inputs[j];
                        char reading[96];
                        if (i.Kind == PoseSource::Rotation)
                            std::snprintf(reading, sizeof reading, "%.3f  %.3f  %.3f  %.3f", v.x, v.y, v.z, v.w);
                        else
                            std::snprintf(reading, sizeof reading, "%.4f", v.x);
                        PropertyGrid::Text("Current", reading);
                    }
                },
                [&](size_t j) {
                    for (auto& p : d.Samples)
                        if (j < p.Inputs.size())
                            p.Inputs.erase(p.Inputs.begin() + j);
                });
            entries(
                "Outputs",
                d.Outputs,
                [](auto& o) { return o.Name; },
                [&](PoseOutput& o, size_t j) {
                    changed |= PropertyGrid::InputText("Channel", o.Name);
                    const char* kinds[] = {"Shape key", "Material", "Parameter", "Rotation", "Translation"};
                    combo("Type", o.Kind, kinds);
                    if (o.Kind == PoseTarget::Shape)
                        pick("Shape", o.Target, shapes);
                    else if (o.Kind == PoseTarget::Parameter)
                        pick("Parameter", o.Target, parameters);
                    else if (o.Kind == PoseTarget::Material)
                    {
                        changed |= PropertyGrid::InputText("Parameter", o.Target);
                        if (PropertyGrid::Row("Material") && ImGui::BeginCombo("##uniform", o.Target.c_str()))
                        {
                            // Reflect on demand. Allow typing a name while the shader is still loading.
                            if (ui.GetScene() && ui.GetAssets())
                                for (auto mesh : ui.GetScene()->GetMeshEntities(entity))
                                {
                                    if (!mesh.HasComponent<MeshComponent>() &&
                                        !mesh.HasComponent<EditableMeshComponent>())
                                        continue;
                                    auto& slots = mesh.HasComponent<MeshComponent>() ?
                                                      mesh.GetComponent<MeshComponent>().Materials :
                                                      mesh.GetComponent<EditableMeshComponent>().Materials;
                                    for (auto id : slots)
                                    {
                                        auto material = ui.GetAssets()->Request<MaterialDataAsset>(id);
                                        if (!material.IsReady())
                                            continue;
                                        auto                       shaderID = material.Asset->GetData().Shader;
                                        Ref<const ShaderDataAsset> shader;
                                        if (shaderID.IsValid())
                                        {
                                            auto status = ui.GetAssets()->Request<ShaderDataAsset>(shaderID);
                                            if (!status.IsReady())
                                                continue;
                                            shader = status.Asset;
                                        }
                                        auto description = DescribeMaterial(shader ? &shader->GetData() : nullptr);
                                        if (auto schema = std::get_if<MaterialSchema>(&description))
                                            for (auto& parameter : schema->Parameters)
                                                if (parameter.ValueCount() == 1)
                                                    materials.push_back(parameter.Name);
                                    }
                                }
                            std::sort(materials.begin(), materials.end());
                            materials.erase(std::unique(materials.begin(), materials.end()), materials.end());
                            for (auto& name : materials)
                                if (ImGui::Selectable(name.c_str(), name == o.Target))
                                    o.Target = name, changed = true;
                            ImGui::EndCombo();
                        }
                    }
                    else
                    {
                        changed |= JointCombo("Joint", o.Target, s);
                        changed |= PropertyGrid::Vec3("Axis", o.Axis);
                    }
                    if (o.Kind <= PoseTarget::Parameter)
                        changed |= PropertyGrid::Checkbox("Replace", o.Replace);
                    changed |= PropertyGrid::Checkbox("Clamp", o.Clamp);
                    if (o.Clamp)
                    {
                        changed |= PropertyGrid::Float("Lower", o.Lower);
                        changed |= PropertyGrid::Float("Upper", o.Upper);
                    }
                    if (live && j < live->Outputs.size())
                        PropertyGrid::Text("Current", std::to_string(live->Outputs[j]));
                    if (d.Solver == PoseSolver::Curve)
                    {
                        auto& keys = o.Curve.Keys;
                        int   del  = -1;
                        for (int l = 0; l < int(keys.size()); l++)
                        {
                            ImGui::PushID(l);
                            if (PropertyGrid::Row("Key"))
                            {
                                float v[] = {float(keys[l].Time), keys[l].Value};
                                ImGui::SetNextItemWidth(-35);
                                if (ImGui::DragFloat2("##xy", v, .01f))
                                {
                                    keys[l] = {v[0], v[1]};
                                    changed = true;
                                }
                                ImGui::SameLine();
                                if (ImGui::SmallButton(ICON_FA_TRASH))
                                    del = l;
                            }
                            ImGui::PopID();
                        }
                        if (del >= 0)
                        {
                            keys.erase(keys.begin() + del);
                            changed = true;
                        }
                        if (PropertyGrid::Row("") && ImGui::SmallButton("Add key"))
                        {
                            keys.push_back({keys.empty() ? 0. : keys.back().Time + 1, 0});
                            changed = true;
                        }
                        std::sort(keys.begin(), keys.end(), [](auto& x, auto& y) { return x.Time < y.Time; });
                    }
                },
                [&](size_t j) {
                    for (auto& p : d.Samples)
                        if (j < p.Outputs.size())
                            p.Outputs.erase(p.Outputs.begin() + j);
                });
            if (d.Solver != PoseSolver::Curve && PropertyGrid::BeginGroup("Samples"))
            {
                PropertyGrid::BeginFree();
                int del     = -1;
                int columns = int(d.Inputs.size() + d.Outputs.size() + 2);
                if (columns <= 64 &&
                    ImGui::BeginTable("##poses",
                                      columns,
                                      ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollX,
                                      ImVec2(0, ImGui::GetFrameHeightWithSpacing() * (d.Samples.size() + 1.5f))))
                {
                    for (auto& i : d.Inputs)
                        ImGui::TableSetupColumn(i.Joint.c_str(),
                                                ImGuiTableColumnFlags_WidthFixed,
                                                i.Kind == PoseSource::Rotation ? 190.f : 85.f);
                    for (auto& o : d.Outputs)
                        ImGui::TableSetupColumn(o.Name.c_str(), ImGuiTableColumnFlags_WidthFixed, 85);
                    ImGui::TableSetupColumn("Weight", ImGuiTableColumnFlags_WidthFixed, 85);
                    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 28);
                    ImGui::TableHeadersRow();
                    for (size_t j = 0; j < d.Samples.size(); j++)
                    {
                        auto& p = d.Samples[j];
                        p.Inputs.resize(d.Inputs.size(), glm::vec4(0));
                        p.Outputs.resize(d.Outputs.size());
                        ImGui::PushID(int(j));
                        ImGui::TableNextRow();
                        int id = 0;
                        for (auto& x : p.Inputs)
                        {
                            ImGui::TableNextColumn();
                            ImGui::PushID(id);
                            ImGui::SetNextItemWidth(-1);
                            changed |=
                                (d.Inputs[id++].Kind == PoseSource::Rotation ? ImGui::DragFloat4("##v", &x.x, .01f) :
                                                                               ImGui::DragFloat("##v", &x.x, .01f));
                            ImGui::PopID();
                        }
                        for (auto& y : p.Outputs)
                        {
                            ImGui::TableNextColumn();
                            ImGui::PushID(id++);
                            ImGui::SetNextItemWidth(-1);
                            changed |= ImGui::DragFloat("##v", &y, .01f);
                            ImGui::PopID();
                        }
                        ImGui::TableNextColumn();
                        float w = live && j < live->Weights.size() ? float(live->Weights[j]) : 0;
                        char  label[32];
                        std::snprintf(label, sizeof label, "%.3f", w);
                        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, EditorTheme::Colors().Accent);
                        ImGui::ProgressBar(std::abs(w), {-1, 0}, label);
                        ImGui::PopStyleColor();
                        ImGui::TableNextColumn();
                        if (ImGui::SmallButton(ICON_FA_TRASH))
                            del = int(j);
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                if (del >= 0)
                {
                    d.Samples.erase(d.Samples.begin() + del);
                    changed = true;
                }
                if (ImGui::Button("Add sample"))
                {
                    d.Samples.emplace_back();
                    changed = true;
                }
                ImGui::SameLine();
                ImGui::BeginDisabled(!live || live->Inputs.size() != d.Inputs.size());
                if (ImGui::Button("Capture current pose") && live)
                {
                    d.Samples.push_back({live->Inputs, std::vector<float>(d.Outputs.size())});
                    changed = true;
                }
                ImGui::EndDisabled();
                PropertyGrid::EndFree();
                PropertyGrid::EndGroup();
            }
            PropertyGrid::EndGroup();
        }
        ImGui::PopID();
    }
    if (remove >= 0)
    {
        edited.Drivers.erase(edited.Drivers.begin() + remove);
        changed = true;
    }
    if (ImGui::Button(ICON_FA_PLUS " Add driver"))
    {
        edited.Drivers.emplace_back().Name = "Driver " + std::to_string(edited.Drivers.size() + 1);
        changed                            = true;
    }
    if (changed)
    {
        if (edited.Validate())
        {
            for (auto& driver : edited.Drivers)
                for (auto& output : driver.Outputs)
                    if (output.Kind == PoseTarget::Material &&
                        !entity.HasComponent<MaterialParameterDriversComponent>())
                        entity.AddComponent<MaterialParameterDriversComponent>();
            entity.SetComponent<PoseDriverComponent>(std::move(edited));
        }
        else
            c.EditWarning = edited.Warning;
    }
}