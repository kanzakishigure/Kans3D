#include "Kans3D/Asset/Importer/Sprite/SpriteRigImport.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include "Panels/Sprite/SpriteDocument.h"

namespace Kans
{
    bool SpriteDocument::FitsPicture(const Frames& frames)
    {
        auto metadata          = m_Source;
        metadata.SpriteRecords = WriteSpriteRecords(frames);
        auto encoded           = SourceAssetMetaSerializer::Encode(m_File, metadata);
        if (auto error = std::get_if<AssetError>(&encoded))
            return Fail(error->Message + ". Increase mesh spacing.");
        return true;
    }
    void SpriteDocument::SyncSkeletonID(Frames& frames, const SourceAssetMetadata& current)
    {
        auto key = current.LocalIDs.find(SpriteSkeletonKey);
        if (key == current.LocalIDs.end())
            return;
        for (auto& row : frames)
            if (row.Rig && row.Rig->SkeletonLocal != key->second)
            {
                auto copy           = CreateRef<SpriteRig>(*row.Rig);
                copy->SkeletonLocal = key->second;
                row.Rig             = std::move(copy);
            }
    }
    bool SpriteDocument::PublishedRig(const SourceAssetMetadata& current)
    {
        // Only accept the importer's first ID assignment to the last saved records.
        // Edits made while it ran belong to the working copy and its undo history.
        const auto key = current.LocalIDs.find(SpriteSkeletonKey);
        Frames     saved;
        if (key == current.LocalIDs.end() || !key->second || !Read(ReadSpriteRecords(m_Source.SpriteRecords), saved) ||
            std::none_of(
                saved.begin(), saved.end(), [](const auto& row) { return row.Rig && !row.Rig->SkeletonLocal; }))
            return false;
        SyncSkeletonID(saved, current);
        if (WriteSpriteRecords(saved) != current.SpriteRecords)
            return false;
        SyncSkeletonID(m_Frames, current);
        return true;
    }
    bool SpriteDocument::RigParts(int spacing)
    {
        if (spacing < 1 || m_Image.Mips.empty())
            return Fail("Choose a positive mesh spacing.");
        Frames frames = m_Frames;
        if (frames.empty())
            frames.push_back({NextID(), m_File.stem().u8string(), {0, 0, m_Image.Width, m_Image.Height}});
        std::vector<SpriteBone> bones;
        for (auto& frame : frames)
            if (frame.Rig && !frame.Removed)
            {
                bones = frame.Rig->Bones;
                break;
            }
        auto size   = [&](const SpriteRegion& row) { return glm::vec2(row.Rect.z, row.Rect.w) / m_Units; };
        auto origin = [&](const SpriteRegion& row) {
            return (glm::vec2(row.Rect.x, m_Image.Height - row.Rect.y - row.Rect.w) -
                    glm::vec2(m_Image.Width, m_Image.Height) * .5f) /
                   m_Units;
        };
        // Start with one rigid bone per cut. A seam then needs no weight painting.
        for (auto& row : frames)
        {
            if (row.Removed || row.Rig)
                continue;
            auto p = origin(row), s = size(row);
            auto name = row.Name;
            while (std::any_of(bones.begin(), bones.end(), [&](const SpriteBone& b) { return b.Name == name; }))
                name += "_";
            int order = int(bones.size());
            bones.push_back({name, -1, p + s * glm::vec2(.5f, .9f), p + s * glm::vec2(.5f, .1f), order});
            auto rig    = CreateRef<SpriteRig>();
            rig->Origin = p;
            rig->Size   = s;
            rig->Order  = order;
            rig->Bones  = bones;
            if (!rig->Outline(m_Image, row, uint32_t(spacing)))
                return Fail("No visible pixels in " + row.Name);
            for (uint32_t i = 0; i < rig->Points.size(); ++i)
                rig->Paint(i, uint32_t(order), 1);
            row.Rig = std::move(rig);
        }
        if (bones.empty())
            return Fail("Cut or add a frame first.");
        for (auto& row : frames)
            if (row.Rig && !row.Removed)
            {
                auto copy   = CreateRef<SpriteRig>(*row.Rig);
                copy->Bones = bones;
                if (!copy->Valid())
                    return Fail("Check the bones on " + row.Name);
                row.Rig = std::move(copy);
            }
        if (!FitsPicture(frames))
            return false;
        m_Frames = std::move(frames);
        Changed();
        m_Error.clear();
        return true;
    }

    namespace
    {
        float WeightOf(const MeshSkinVertex& skin, uint32_t joint)
        {
            for (int i = 0; i < 4; ++i)
                if (skin.Joints[i] == joint && skin.Weights[i] > 0)
                    return skin.Weights[i];
            return 0;
        }
        AnimationPose Preview(const SkeletonData& skeleton, const SpriteBones& state)
        {
            AnimationPose pose;
            RestPose(skeleton, pose);
            for (size_t j = 0; j < skeleton.Joints.size(); ++j)
                if (auto it = state.Turns.find(skeleton.Joints[j].Name); it != state.Turns.end())
                    pose.Local[j].Rotation *= glm::angleAxis(glm::radians(it->second), glm::vec3(0, 0, 1));
            BuildModelPose(skeleton, pose);
            return pose;
        }
    } // namespace

    bool SpriteDocument::AutoWeights(uint64_t local)
    {
        for (auto& row : m_Frames)
            if (row.Local == local && !row.Removed && row.Rig)
            {
                auto rig = CreateRef<SpriteRig>(*row.Rig);
                rig->AutoWeights();
                if (!rig->Valid())
                    return Fail("Check the bones on " + row.Name);
                auto frames                                = m_Frames;
                frames[size_t(&row - m_Frames.data())].Rig = rig;
                if (!FitsPicture(frames))
                    return false;
                row.Rig = std::move(rig);
                m_Error.clear();
                Changed();
                return true;
            }
        return Fail("Choose a rigged part.");
    }

    void SpriteDocument::BonePage()
    {
        auto& ui = m_Bones;
        if (ImGui::Button("Back to cuts"))
        {
            ui.Open = false;
            return;
        }
        if (std::any_of(
                m_Frames.begin(), m_Frames.end(), [](const SpriteRegion& row) { return !row.Removed && !row.Rig; }) ||
            m_Frames.empty())
        {
            ImGui::SameLine();
            if (ImGui::Button("Rig parts"))
                RigParts(ui.Spacing);
        }
        SpriteRegion* active = nullptr;
        for (auto& frame : m_Frames)
            if (!frame.Removed && frame.Rig && (!active || frame.Local == ui.Frame))
                active = &frame;
        if (!active)
            return;
        ui.Frame = active->Local;
        auto rig = CreateRef<SpriteRig>(*active->Rig);
        if (ui.Point >= rig->Points.size())
            ui.Point = 0;
        if (ui.Joint >= rig->Bones.size())
            ui.Joint = 0;
        const auto         skeleton = rig->Skeleton();
        const auto         pose     = Preview(skeleton, ui);
        bool               changed = false, shared = false;
        std::optional<int> newParent;
        ImGui::SameLine();
        if (ImGui::Button("Reset pose"))
            ui.Turns.clear();
        ImGui::SameLine();
        if (ImGui::Button("Fit figure"))
            ui.Zoom = 0;
        auto canvas = [&] {
            if (!Upload())
                return;
            auto extent = ImGui::GetContentRegionAvail(), origin = ImGui::GetCursorScreenPos();
            if (extent.x <= 0 || extent.y <= 0)
                return;
            auto draw = ImGui::GetWindowDrawList();
            ImGui::InvisibleButton(
                "##figure", extent, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
            auto& io    = ImGui::GetIO();
            bool  hover = ImGui::IsItemHovered();
            if (ui.Zoom == 0)
            {
                ui.Zoom = .88f * m_Units * std::fmin(extent.x / m_Image.Width, extent.y / m_Image.Height);
                ui.Pan  = {};
            }
            if (hover && io.MouseWheel)
                ui.Zoom *= std::pow(1.15f, io.MouseWheel);
            if (ImGui::IsItemActive() && ImGui::IsMouseDown(2))
                ui.Pan += glm::vec2(io.MouseDelta.x, io.MouseDelta.y);
            auto      centre = glm::vec2(origin.x + extent.x * .5f, origin.y + extent.y * .5f) + ui.Pan;
            auto      screen = [&](glm::vec2 p) { return ImVec2(centre.x + p.x * ui.Zoom, centre.y - p.y * ui.Zoom); };
            glm::vec2 cursor(io.MousePos.x, io.MousePos.y);
            auto      model    = (cursor - centre) / glm::vec2(ui.Zoom, -ui.Zoom);
            auto      distance = [&](glm::vec2 p) { return glm::distance(model, p) * ui.Zoom; };
            bool      click    = hover && ImGui::IsMouseClicked(0);
            std::vector<const SpriteRegion*> parts;
            std::set<std::string>            seen;
            for (const auto& row : m_Frames)
                if (!row.Removed && row.Rig)
                {
                    auto& category = row.Rig->Category;
                    if (!category.empty() &&
                        (category == rig->Category ? row.Local != active->Local : !seen.insert(category).second))
                        continue;
                    parts.push_back(&row);
                }
            std::stable_sort(parts.begin(), parts.end(), [](const SpriteRegion* a, const SpriteRegion* b) {
                return a->Rig->Order < b->Rig->Order;
            });
            auto deformed = [&](const SpriteRig& part, uint32_t i) {
                auto p = part.Position(i);
                if (auto shape = part.Shapes.find(ui.Shape); shape != part.Shapes.end())
                    if (auto it = shape->second.find(i); it != shape->second.end())
                        p += it->second;
                return glm::vec2(EvaluateSkinningPosition(glm::vec3(p, 0), part.Points[i].Skin, pose.Palette));
            };
            draw->PushTexture(ImTextureID(m_Preview[m_Alpha]->GetImGuiTextureID()));
            for (auto row : parts)
            {
                auto        rect = row->Rect;
                const auto& part = *row->Rig;
                if (part.Bones.size() != pose.Palette.size())
                    continue;
                for (size_t i = 0; i < part.Indices.size(); i += 3)
                {
                    draw->PrimReserve(3, 3);
                    for (size_t k = i; k < i + 3; ++k)
                    {
                        auto v  = part.Indices[k];
                        auto uv = part.Points[v].UV;
                        draw->PrimVtx(screen(deformed(part, v)),
                                      {(rect.x + rect.z * uv.x) / m_Image.Width,
                                       1 - (rect.y + rect.w * (1 - uv.y)) / m_Image.Height},
                                      IM_COL32_WHITE);
                    }
                }
            }
            draw->PopTexture();
            using Drag = SpriteBones::Drag;
            if (!ImGui::IsItemActive() || !ImGui::IsMouseDown(0) || ui.Tool != 0)
                ui.Handle = Drag::None;
            if (click && ui.Tool == 0)
                ui.Handle = io.KeyShift ? Drag::Part : Drag::None;
            if (ui.Handle != Drag::None && ImGui::IsMouseDragging(0) && ui.Turns.empty())
            {
                auto move = glm::vec2(io.MouseDelta.x, -io.MouseDelta.y) / ui.Zoom;
                if (ui.Handle == Drag::Part)
                {
                    rig->Origin += move;
                    changed = true;
                }
                else if (ui.DragJoint < rig->Bones.size())
                {
                    auto& selected = rig->Bones[ui.DragJoint];
                    (ui.Handle == Drag::Start ? selected.Start : selected.End) += move;
                    shared = true;
                }
            }
            if (ui.Tool == 1 || ui.Tool == 2)
            {
                float    best     = 10;
                uint32_t selected = UINT32_MAX;
                for (size_t t = 0; t < rig->Indices.size(); t += 3)
                    for (size_t i = 0; i < 3; ++i)
                        draw->AddLine(screen(deformed(*rig, rig->Indices[t + i])),
                                      screen(deformed(*rig, rig->Indices[t + (i + 1) % 3])),
                                      IM_COL32(255, 255, 255, 120));
                if (ui.Tool == 2 && hover && io.KeyCtrl)
                    draw->AddCircle(io.MousePos, ui.Radius, IM_COL32_WHITE);
                for (uint32_t i = 0; i < rig->Points.size(); ++i)
                {
                    auto p = deformed(*rig, i);
                    auto d = distance(p);
                    if (d < best)
                    {
                        best     = d;
                        selected = i;
                    }
                    if (ui.Tool == 2 && io.KeyCtrl && ImGui::IsItemActive() && ImGui::IsMouseDown(0) &&
                        d <= ui.Radius && WeightOf(rig->Points[i].Skin, ui.Joint) != ui.Weight)
                        changed |= rig->Paint(i, ui.Joint, ui.Weight);
                    auto w = WeightOf(rig->Points[i].Skin, ui.Joint);
                    draw->AddCircleFilled(
                        screen(p), i == ui.Point ? 5.f : 3.f, IM_COL32(int(255 * w), 130, int(255 * (1 - w)), 255));
                }
                if (click && selected != UINT32_MAX)
                {
                    if (io.KeyShift && ui.Tool == 1)
                    {
                        if (rig->TurnEdge(ui.Point, selected))
                            changed = true;
                        else
                            Fail("Choose the ends of an inside edge.");
                    }
                    ui.Point = selected;
                }
                else if (click && ui.Tool == 1 && io.KeyCtrl)
                {
                    if (!ui.Turns.empty() || !ui.Shape.empty())
                        Fail("Reset the pose and clear the shape first.");
                    else if (rig->Split((model - rig->Origin) / rig->Size))
                    {
                        changed  = true;
                        ui.Point = uint32_t(rig->Points.size() - 1);
                    }
                    else
                        Fail("Click inside a triangle.");
                }
            }
            for (uint32_t j = 0; j < rig->Bones.size(); ++j)
            {
                const auto& bone  = rig->Bones[j];
                auto        start = glm::vec2(pose.Model[j][3]);
                auto        end   = glm::vec2(pose.Palette[j] * glm::vec4(bone.End, 0, 1));
                if (click && ui.Tool == 0 && !io.KeyShift && (distance(start) < 10 || distance(end) < 10))
                {
                    ui.DragJoint = ui.Joint = j;
                    ui.Handle               = distance(start) < distance(end) ? Drag::Start : Drag::End;
                }
                auto color = j == ui.Joint ? IM_COL32(255, 191, 54, 255) : IM_COL32(78, 217, 255, 220);
                draw->AddLine(screen(start), screen(end), color, 3);
                draw->AddCircleFilled(screen(start), 5, color);
            }
        };
        auto details = [&] {
            if (PropertyGrid::Begin("Figure"))
            {
                if (PropertyGrid::Row("Part") && ImGui::BeginCombo("##part", active->Name.c_str()))
                {
                    for (const auto& row : m_Frames)
                        if (!row.Removed && row.Rig && ImGui::Selectable(row.Name.c_str(), row.Local == ui.Frame))
                        {
                            ui.Frame = row.Local;
                            ui.Point = 0;
                            ui.Joint = row.Rig->Points.front().Skin.Joints[0];
                        }
                    ImGui::EndCombo();
                }
                const char* tools[] = {"Bones", "Mesh", "Weights", "Preview"};
                PropertyGrid::Combo("Tool", tools, 4, ui.Tool);
                auto& bone = rig->Bones[ui.Joint];
                if (PropertyGrid::Row("Bone") && ImGui::BeginCombo("##bone", bone.Name.c_str()))
                {
                    for (uint32_t i = 0; i < rig->Bones.size(); ++i)
                        if (ImGui::Selectable(rig->Bones[i].Name.c_str(), i == ui.Joint))
                            ui.Joint = i;
                    ImGui::EndCombo();
                }
                float turn = ui.Turns.count(bone.Name) ? ui.Turns.at(bone.Name) : 0.f;
                if (PropertyGrid::Float("Turn", turn, .5f, -180, 180, "%.1f deg"))
                {
                    if (turn == 0)
                        ui.Turns.erase(bone.Name);
                    else
                        ui.Turns[bone.Name] = turn;
                }
                auto pair = [](const char* name, glm::vec2& value) {
                    if (!PropertyGrid::Row(name))
                        return false;
                    ImGui::PushID(name);
                    bool edited = ImGui::DragFloat2("##pair", &value.x, .005f, 0, 0, "%.3f");
                    ImGui::PopID();
                    return edited;
                };
                if (ui.Tool == 0)
                {
                    shared |= PropertyGrid::InputText("Name", bone.Name);
                    if (PropertyGrid::Row("Parent") &&
                        ImGui::BeginCombo("##parent", bone.Parent < 0 ? "None" : rig->Bones[bone.Parent].Name.c_str()))
                    {
                        for (int i = -1; i < int(rig->Bones.size()); ++i)
                            if (i != int(ui.Joint) &&
                                ImGui::Selectable(i < 0 ? "None" : rig->Bones[i].Name.c_str(), bone.Parent == i))
                            {
                                newParent = i;
                                shared    = true;
                            }
                        ImGui::EndCombo();
                    }
                    shared |= pair("Start", bone.Start);
                    shared |= pair("End", bone.End);
                    if (PropertyGrid::Row("Bone order"))
                        shared |= ImGui::InputInt("##boneorder", &bone.Order);
                    changed |= PropertyGrid::InputText("Category", rig->Category);
                    if (PropertyGrid::Row("Part order"))
                        changed |= ImGui::InputInt("##order", &rig->Order);
                    changed |= pair("Position", rig->Origin);
                    changed |= pair("Size", rig->Size);
                }
                if (ui.Tool == 1)
                {
                    PropertyGrid::Int(
                        "Spacing in pixels", ui.Spacing, 1, int(std::fmax(m_Image.Width, m_Image.Height)));
                    changed |= pair("Point", rig->Points[ui.Point].UV);
                    PropertyGrid::InputText("Shape", ui.Shape);
                    if (!ui.Shape.empty())
                    {
                        auto& delta = rig->Shapes[ui.Shape].try_emplace(ui.Point, glm::vec2(0)).first->second;
                        changed |= pair("Shape offset", delta);
                    }
                }
                if (ui.Tool == 2)
                {
                    PropertyGrid::Float("Brush radius",
                                        ui.Radius,
                                        1,
                                        1,
                                        std::fmax(ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y));
                    PropertyGrid::Float("Brush weight", ui.Weight, .01f, 0, 1);
                    float w = WeightOf(rig->Points[ui.Point].Skin, ui.Joint);
                    if (PropertyGrid::Float("Point weight", w, .01f, 0, 1))
                    {
                        if (rig->Paint(ui.Point, ui.Joint, w))
                            changed = true;
                        else
                            Fail("Add weight to another bone first.");
                    }
                }
                PropertyGrid::End();
            }
            if (ui.Tool == 0)
                ImGui::TextWrapped("Drag a bone end. Shift-drag to move the part. Reset the pose before dragging.");
            if (ui.Tool == 0 && ImGui::Button("Add child bone"))
            {
                auto b   = rig->Bones[ui.Joint];
                b.Parent = int(ui.Joint);
                b.Start  = b.End;
                b.End += b.Start - rig->Bones[ui.Joint].Start;
                do
                {
                    b.Name += " child";
                } while (skeleton.FindJoint(b.Name) >= 0);
                rig->Bones.push_back(b);
                ui.Joint = uint32_t(rig->Bones.size() - 1);
                shared   = true;
            }
            if (ui.Tool == 1)
            {
                ImGui::TextWrapped("Ctrl-click inside a triangle to split it. Select a point and Shift-click its "
                                   "neighbour to turn an edge.");
                if (ImGui::Button("Rebuild mesh and weights"))
                {
                    if (rig->Outline(m_Image, *active, uint32_t(ui.Spacing)))
                    {
                        auto frames                                  = m_Frames;
                        frames[size_t(active - m_Frames.data())].Rig = rig;
                        if (!FitsPicture(frames))
                            return;
                        ui.Point = 0;
                        changed  = true;
                    }
                    else
                        Fail("No visible pixels in " + active->Name);
                }
                if (!rig->Shapes.empty())
                    ImGui::TextWrapped("Rebuilding clears shape offsets.");
            }
            if (ui.Tool == 2)
            {
                ImGui::TextWrapped("Click to select a point. Ctrl-drag to paint.");
                if (ImGui::Button("Auto weights"))
                    AutoWeights(active->Local);
                ImGui::SameLine();
                if (ImGui::Button("Smooth"))
                {
                    rig->Smooth();
                    changed = true;
                }
                if (ImGui::Button("Bind part to bone"))
                {
                    for (uint32_t i = 0; i < rig->Points.size(); ++i)
                        rig->Paint(i, ui.Joint, 1);
                    changed = true;
                }
            }
            if (PlaceFigure)
            {
                ImGui::Separator();
                if (IsDirty())
                    ImGui::TextWrapped("Save the picture before placing the figure.");
                ImGui::BeginDisabled(IsDirty());
                auto place = [&](bool add) {
                    auto figure = SpriteFigure::FromSheet(Source(), m_Source.LocalIDs, m_Frames);
                    figure.Name = m_File.stem().u8string();
                    for (size_t j = 0; j < skeleton.Joints.size(); ++j)
                        if (ui.Turns.count(skeleton.Joints[j].Name))
                            figure.Pose.emplace(
                                skeleton.Joints[j].Name,
                                std::make_pair(skeleton.Joints[j].RestLocal.Rotation, pose.Local[j].Rotation));
                    if (figure.Parts.empty())
                        Fail("Wait for the saved picture to finish importing.");
                    else if (!PlaceFigure(figure, add))
                        Fail(add ? "Select a figure with matching bone names." : "Open a scene in edit mode.");
                    else
                        m_Error.clear();
                };
                if (ImGui::Button(ui.Turns.empty() ? "Add figure" : "Add animated figure"))
                    place(false);
                if (ImGui::Button("Add parts to selection"))
                    place(true);
                ImGui::EndDisabled();
            }
        };
        DrawSpritePanels(canvas, details);
        if (!changed && !shared)
            return;
        const auto joint = ui.Joint;
        if (newParent)
        {
            auto name = rig->Bones[joint].Name;
            if (!rig->Reparent(joint, *newParent))
            {
                Fail("A bone cannot be its own ancestor.");
                return;
            }
            for (uint32_t j = 0; j < rig->Bones.size(); ++j)
                if (rig->Bones[j].Name == name)
                    ui.Joint = j;
        }
        if (!rig->Valid())
        {
            Fail("Check bone names, lengths, point positions and triangles.");
            return;
        }
        auto before = active->Rig;
        active->Rig = rig;
        if (shared)
            for (auto& row : m_Frames)
                if (&row != active && row.Rig)
                {
                    if (row.Rig->Bones.size() != before->Bones.size() ||
                        !std::equal(before->Bones.begin(),
                                    before->Bones.end(),
                                    row.Rig->Bones.begin(),
                                    [](const SpriteBone& a, const SpriteBone& b) {
                                        return a.Name == b.Name && a.Parent == b.Parent;
                                    }))
                        continue;
                    auto copy = CreateRef<SpriteRig>(*row.Rig);
                    if (newParent)
                        copy->Reparent(joint, *newParent);
                    copy->Bones = rig->Bones;
                    row.Rig     = std::move(copy);
                }
        m_Error.clear();
        Changed(true);
    }
} // namespace Kans
