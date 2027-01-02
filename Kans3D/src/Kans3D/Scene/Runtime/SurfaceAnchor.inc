    uint64_t MeshAsset::TopologyHash() const
    {
        if (m_Geometry)
            return m_Geometry->TopologyHash();
        std::call_once(m_TopologyOnce, [&] {
            uint64_t hash   = 14695981039346656037ull;
            auto     append = [&](uint64_t v) { hash = (hash ^ v) * 1099511628211ull; };
            append(m_Data.Vertices.size());
            append(m_Data.Indices.size());
            for (auto& s : m_Data.Sections)
            {
                append(s.FirstIndex);
                append(s.IndexCount);
            }
            for (auto index : m_Data.Indices)
                append(index);
            m_Topology = hash;
        });
        return m_Topology;
    }

    const std::array<uint32_t, 8>& MeshAsset::IncidentTriangles(uint32_t vertex) const
    {
        if (m_Geometry)
            return m_Geometry->IncidentTriangles(vertex);
        std::call_once(m_IncidentOnce, [&] {
            m_Incident.resize(m_Data.Vertices.size());
            for (auto& row : m_Incident)
                row.fill(UINT32_MAX);
            for (uint32_t i = 0; i < m_Data.Indices.size(); ++i)
                for (auto& slot : m_Incident.at(m_Data.Indices[i]))
                    if (slot == UINT32_MAX)
                    {
                        slot = i - i % 3;
                        break;
                    }
        });
        return m_Incident.at(vertex);
    }

    namespace
    {
        glm::vec3 Triple(const std::array<float, 3>& v) { return {v[0], v[1], v[2]}; }
        glm::vec3 Unit(glm::vec3 v) { return glm::dot(v, v) > 1e-20f ? glm::normalize(v) : glm::vec3(0); }

        // Match RenderAssetCache canonicalization, sparse morph accumulation and SkinningEvaluationGLSL.
        bool SkinAnchorVertex(const AnchorSurface& surface, uint32_t index, glm::vec3& p, glm::vec3& n)
        {
            const auto& d    = surface.Asset.GetGeometry();
            const auto* pose = surface.Pose;
            const auto& v    = d.Vertices[index];
            p                       = Triple(v.Position);
            n                       = Triple(v.Normal);
            glm::mat3       model   = glm::mat3(surface.World);
            const bool      skin    = pose && !d.Skin.empty();
            const glm::mat4 bind    = skin ? d.SkinBindTransform : glm::mat4(1);
            const auto      normals = glm::transpose(glm::inverse(glm::mat3(bind)));
            p                       = glm::vec3(bind * glm::vec4(p, 1));
            // Keep base and deltas at the same scale until the final normalization.
            n = normals * n;
            for (auto& key : d.MorphTargets)
            {
                float weight = key.DefaultWeight;
                if (pose)
                    for (size_t j = 0; j < pose->ShapeKeys.size() && j < pose->MorphWeights.size(); ++j)
                        if (pose->ShapeKeys[j].Name == key.Name)
                        {
                            weight = pose->MorphWeights[j];
                            break;
                        }
                if (!weight || !std::isfinite(weight))
                    continue;
                auto it =
                    std::lower_bound(key.Deltas.begin(), key.Deltas.end(), index, [](const auto& delta, uint32_t id) {
                        return delta.Vertex < id;
                    });
                if (it != key.Deltas.end() && it->Vertex == index)
                {
                    p += glm::mat3(bind) * Triple(it->Position) * weight;
                    n += normals * Triple(it->Normal) * weight;
                }
            }
            if (skin)
            {
                const auto& influences = d.Skin.at(index);
                for (int i = 0; i < 4; ++i)
                    if (influences.Weights[i] != 0 && influences.Joints[i] >= pose->Palette.size())
                        return false;
                const auto* settings = surface.Deformation;
                const auto mode = settings ? settings->Mode : SkinningMode::Linear;
                float weight = 0;
                if (mode == SkinningMode::Blend)
                {
                    const unsigned channel = settings->BlendChannel;
                    if (channel >= v.Color.size())
                        return false;
                    if (!settings->BlendTexture)
                        weight = v.Color[channel];
                    else if (surface.BlendMap)
                        weight = SampleTextureChannel(*surface.BlendMap, v.UV[0], v.UV[1], channel);
                }
                glm::mat3 basis;
                p = EvaluateSkinningPosition(p, influences, pose->Palette, mode, weight, &basis);
                model *= basis;
            }
            p = glm::vec3(surface.World * glm::vec4(p, 1));
            n = Unit(glm::transpose(glm::inverse(model)) * n);
            return Finite(p);
        }

        bool Corner(const AnchorSurface& surface, uint32_t index, glm::vec3& p, glm::vec3& n)
        {
            if (surface.RestOnly)
            {
                const auto& v = surface.Asset.GetGeometry().Vertices[index];
                p = Triple(v.Position);
                n = Triple(v.Normal);
                return true;
            }
            if (!surface.CacheFrame)
                return SkinAnchorVertex(surface, index, p, n);

            // CA7 has already interpolated its decoded ring and normalized the stream normals.
            // RenderWorld replaces the skin draw, so do not apply morphs or skinning a second time.
            const auto& v = surface.CacheFrame->Vertices[index];
            p = glm::vec3(surface.World * glm::vec4(Triple(v.Position), 1));
            n = Unit(glm::transpose(glm::inverse(glm::mat3(surface.World))) * Triple(v.Normal));
            return Finite(p);
        }

        glm::vec3 FaceTangent(const MeshData& d, uint32_t first, const glm::vec3* p)
        {
            auto tex = [&](int i) {
                const auto& t = d.Vertices[d.Indices[first + i]].UV;
                return glm::vec2(t[0], t[1]);
            };
            auto  u = tex(1) - tex(0), v = tex(2) - tex(0);
            float det = u.x * v.y - u.y * v.x;
            auto  a = p[1] - p[0], b = p[2] - p[0];
            return std::abs(det) > 1e-10f ? (a * v.y - b * u.y) / det : a;
        }

        // Project to the face interior or the nearest clamped edge.
        glm::vec3 ClosestWeights(const glm::vec3* p, glm::vec3 point)
        {
            auto  a = p[1] - p[0], b = p[2] - p[0], q = point - p[0], n = glm::cross(a, b);
            float area = glm::dot(n, n);
            if (area > 0)
            {
                float u = glm::dot(glm::cross(q, b), n) / area;
                float v = glm::dot(glm::cross(a, q), n) / area;
                if (u >= 0 && v >= 0 && u + v <= 1)
                    return {1 - u - v, u, v};
            }
            glm::vec3 result(1, 0, 0);
            float     best = FLT_MAX;
            for (int i = 0; i < 3; ++i)
            {
                int   j       = (i + 1) % 3;
                auto  edge    = p[j] - p[i];
                float length2 = glm::dot(edge, edge);
                if (!length2)
                    continue;
                float t    = glm::clamp(glm::dot(point - p[i], edge) / length2, 0.f, 1.f);
                auto  diff = point - p[i] - edge * t;
                if (glm::dot(diff, diff) < best)
                {
                    best      = glm::dot(diff, diff);
                    result    = glm::vec3(0);
                    result[i] = 1 - t;
                    result[j] = t;
                }
            }
            return result;
        }
    } // namespace

    bool AnchorSurface::Bind(SurfaceAnchorComponent& c, uint32_t triangle, glm::vec3 bary) const
    {
        const auto& d = Asset.GetGeometry();
        if (c.Section >= d.Sections.size() || !Finite(bary) || glm::any(glm::lessThan(bary, glm::vec3(-1e-6f))) ||
            std::abs(bary.x + bary.y + bary.z - 1) > 1e-5f)
            return false;
        const auto& s = d.Sections[c.Section];
        if (triangle >= s.IndexCount / 3)
            return false;
        SurfaceSample rest;
        for (int i = 0; i < 3; ++i)
            rest.Add(Triple(d.Vertices[d.Indices[s.FirstIndex + triangle * 3 + i]].Position), glm::vec3(0), bary[i]);
        c.Triangle    = triangle;
        c.Barycentric = bary;
        c.Rest        = rest.Position;
        c.Topology    = Asset.TopologyHash();
        return true;
    }

    bool AnchorSurface::Closest(SurfaceAnchorComponent& c, glm::vec3 point, const glm::vec3* direction) const
    {
        const auto& d = Asset.GetGeometry();
        if (c.Section >= d.Sections.size())
            return false;
        const auto& s    = d.Sections[c.Section];
        float       best = FLT_MAX;
        for (uint32_t t = 0; t < s.IndexCount / 3; ++t)
        {
            glm::vec3 p[3], normal;
            for (int i = 0; i < 3; ++i)
                if (!Corner(*this, d.Indices[s.FirstIndex + 3 * t + i], p[i], normal))
                    return false;
            glm::vec3 bary;
            float     distance;
            if (direction)
            {
                glm::vec2 uv;
                if (!glm::intersectRayTriangle(point, *direction, p[0], p[1], p[2], uv, distance) || distance < 0)
                    continue;
                bary = {1 - uv.x - uv.y, uv.x, uv.y};
            }
            else
            {
                bary = ClosestWeights(p, point);
                SurfaceSample sample;
                for (int i = 0; i < 3; ++i)
                    sample.Add(p[i], normal, bary[i]);
                distance = glm::distance(point, sample.Position);
            }
            if (distance < best && Bind(c, t, bary))
                best = distance;
        }
        return best < FLT_MAX;
    }

    bool AnchorSurface::Evaluate(const SurfaceAnchorComponent& c, SurfaceFrame& frame) const
    {
        auto check = c;
        if (c.Topology != Asset.TopologyHash() || !Bind(check, c.Triangle, c.Barycentric) || !Finite(c.Rest) ||
            glm::distance(check.Rest, c.Rest) > 1e-5f)
            return false;
        const auto&   d     = Asset.GetGeometry();
        auto          first = d.Sections[c.Section].FirstIndex + 3 * c.Triangle;
        SurfaceSample sample;
        glm::vec3     tangent(0);
        auto&         p = frame.Corners;
        for (int i = 0; i < 3; ++i)
        {
            uint32_t  id = d.Indices[first + i];
            glm::vec3 n;
            if (!Corner(*this, id, p[i], n))
                return false;
            if (c.Smooth)
            {
                glm::vec3 sum(0), directions(0);
                for (auto offset : Asset.IncidentTriangles(id))
                {
                    if (offset == UINT32_MAX)
                        break;
                    glm::vec3 q[3], ignored;
                    for (int j = 0; j < 3; ++j)
                        if (!Corner(*this, d.Indices[offset + j], q[j], ignored))
                            return false;
                    auto area = glm::cross(q[1] - q[0], q[2] - q[0]);
                    sum += area;
                    directions += Unit(FaceTangent(d, offset, q)) * glm::length(area);
                }
                if (glm::dot(sum, n) < 0)
                    sum = -sum;
                n = Unit(sum);
                tangent += Unit(directions) * c.Barycentric[i];
            }
            sample.Add(p[i], n, c.Barycentric[i]);
        }
        auto a = p[1] - p[0], b = p[2] - p[0];

        auto z = Unit(sample.Normal);
        if (z == glm::vec3(0))
            z = Unit(glm::cross(a, b));
        if (!c.Smooth || glm::dot(tangent, tangent) < 1e-12f)
            tangent = FaceTangent(d, first, p);
        auto y = Unit(glm::cross(z, tangent));
        if (y == glm::vec3(0))
            return false;
        frame.Rotation = glm::normalize(glm::quat_cast(glm::mat3(glm::cross(y, z), y, z)));
        frame.Position = sample.Position + frame.Rotation * (c.Offset * c.OffsetWeight);
        return Finite(frame.Position);
    }

    YAML::Node EncodeSurfaceAnchor(const SurfaceAnchorComponent& c)
    {
        YAML::Node n;
        n["Mesh"]        = uint64_t(c.Mesh);
        n["Section"]     = c.Section;
        n["Triangle"]    = c.Triangle;
        n["Topology"]    = c.Topology;
        n["Barycentric"] = Vector(c.Barycentric);
        n["Rest"]        = Vector(c.Rest);
        if (c.Offset != glm::vec3(0))
            n["Offset"] = Vector(c.Offset);
        if (c.PositionWeight != 1)
            n["PositionWeight"] = c.PositionWeight;
        if (c.RotationWeight != 1)
            n["RotationWeight"] = c.RotationWeight;
        if (c.OffsetWeight != 1)
            n["OffsetWeight"] = c.OffsetWeight;
        if (c.Smooth)
            n["Smooth"] = true;
        return n;
    }
    SurfaceAnchorComponent DecodeSurfaceAnchor(const YAML::Node& n)
    {
        SurfaceAnchorComponent c;
        c.Mesh           = n["Mesh"].as<uint64_t>();
        c.Section        = n["Section"].as<uint32_t>(0);
        c.Triangle       = n["Triangle"].as<uint32_t>();
        c.Topology       = n["Topology"].as<uint64_t>();
        c.Barycentric    = Vector(n["Barycentric"], glm::vec3(1, 0, 0));
        c.Rest           = Vector(n["Rest"], glm::vec3(0));
        c.Offset         = Vector(n["Offset"], glm::vec3(0));
        c.PositionWeight = n["PositionWeight"].as<float>(1);
        c.RotationWeight = n["RotationWeight"].as<float>(1);
        c.OffsetWeight   = n["OffsetWeight"].as<float>(1);
        c.Smooth         = n["Smooth"].as<bool>(false);
        if (!Finite(c.Offset) || !Finite(c.Rest) || !Finite(c.Barycentric))
            throw std::runtime_error("Invalid surface anchor");
        for (float w : {c.PositionWeight, c.RotationWeight, c.OffsetWeight})
            if (!(w >= 0 && w <= 1))
                throw std::runtime_error("Invalid surface anchor weight");
        return c;
    }

    template<class Action>
    static bool WithSurface(const Scene& scene, const SurfaceAnchorComponent& c, Action&& action)
    {
        auto entity = scene.GetEntityByUUID(c.Mesh);
        if (!entity)
            return false;
        if (entity.HasComponent<MeshComponent>())
        {
            auto section = entity.GetComponent<MeshComponent>().Section;
            if (section && *section != c.Section)
                return false;
        }
        auto asset = scene.ResolveMesh(entity);
        if (!asset)
            return false;
        auto pose = scene.GetSkinningPose(entity);
        auto root = pose && !asset->GetGeometry().Skin.empty() ? scene.GetDeformationRoot(entity) : entity;
        AnchorSurface surface {*asset, pose.get(), scene.GetSpringBoneRenderTransform(root)};
        Ref<const TextureAsset> texture;
        if (pose && entity.HasComponent<MeshComponent>())
        {
            const auto& settings = entity.GetComponent<MeshComponent>().Deformation;
            surface.Deformation = &settings;
            if (settings.Mode == SkinningMode::Blend && settings.BlendTexture && scene.GetAssetManager())
            {
                texture = scene.GetAssetManager()->Request<TextureAsset>(*settings.BlendTexture).Asset;
                if (texture)
                    surface.BlendMap = &texture->GetData();
            }
        }
        if (c.Section == 0 && entity.HasComponent<GeometryCacheComponent>())
        {
            const auto& cache = entity.GetComponent<GeometryCacheComponent>();
            const auto& runtime = cache.Runtime;
            if (runtime && runtime->TopologyMismatch)
                return false;
            if (runtime && runtime->Stream)
            {
                if (runtime->Mesh != asset)
                    return false;
                surface.CacheFrame = &runtime->Stream->Data;
                // RenderWorld replaces the cloth stream but retains its draw transform.
                if (entity.HasComponent<ClothComponent>())
                {
                    const auto& cloth = entity.GetComponent<ClothComponent>();
                    const auto& r = cloth.Runtime;
                    if (cloth.Enabled && cloth.Section == c.Section && r && r->Active && r->BindingValid && r->Stream)
                        surface.World = r->Root;
                }
            }
            else if (!runtime && cache.Product && !cache.Product->Matches(asset->GetGeometry()))
                return false;
        }
        return action(surface);
    }
    bool Scene::EvaluateAnchor(const SurfaceAnchorComponent& c, SurfaceFrame& frame) const
    {
        return WithSurface(*this, c, [&](const auto& surface) { return surface.Evaluate(c, frame); });
    }
    bool Scene::BindAnchor(SurfaceAnchorComponent& c, glm::vec3 point, const glm::vec3* direction) const
    {
        return WithSurface(*this, c, [&](const auto& surface) { return surface.Closest(c, point, direction); });
    }
