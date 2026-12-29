auto& ribbons = output.Ribbons;
ribbons.clear();
// Derived render data follows the entity and never enters a scene snapshot.
struct RibbonStreams
{
    Ref<DynamicVertexStream> Line, Trail;
};
for (auto& [id, instance] : m_Scene->GetVfxWorld().Instances())
{
    if (hidden.count(id))
        continue;
    for (size_t i = 0; i < instance->Emitters().size(); ++i)
    {
        const auto& emitter = instance->Emitters()[i];
        if (!emitter.Failure.empty() || emitter.HiddenByDistance)
            continue;
        const auto& renderers = emitter.Compiled->Settings.Renderers;
        for (size_t j = 0; j < renderers.size(); ++j)
        {
            if (renderers[j].Kind != Vfx::RendererKind::Ribbon)
                continue;
            auto& submission    = ribbons.emplace_back();
            submission.Particle = RibbonSubmission::ParticleSource {i, j};
            auto& draw          = submission.Draw;
            draw.EntityID       = id;
            draw.Material       = instance->MaterialFor(renderers[j].Material);
            draw.WorldBounds    = instance->ParticleBounds(emitter);
            draw.HasWorldBounds = draw.WorldBounds.IsValid();
            for (auto& [name, value] : instance->Parameters())
                if (value.Kind == Vfx::Type::Texture && value.Texture.IsValid())
                    submission.Pictures.push_back(value.Texture);
        }
    }
}
if (!output.ExtractWorld)
    return;
auto submit = [&](Entity entity, const RibbonStyle& style, std::vector<glm::vec3>& points, bool closed, bool isTrail) {
    if (points.size() < 2 || !m_Scene->IsEntityActive(entity) || hidden.count(entity.GetUUID()) ||
        !(m_Scene->EffectiveRenderLayers(entity) & output.RenderLayers))
        return;
    const auto& camera      = output.Scene.sceneCamera;
    const bool  perspective = camera.camera.GetProjectionMatrix()[2][3] != 0;
    auto data = Vfx::BuildRibbonMesh(style,
                                     points,
                                     closed,
                                     perspective ? camera.Position : glm::transpose(glm::mat3(camera.viewMatrix))[2],
                                     perspective);
    if (data.Indices.empty())
        return;
    ViewShaderDraw draw {};
    draw.Transform   = glm::mat4(1);
    draw.RibbonOrder = style.SortingOrder;
    draw.RibbonLit   = style.Lit;
    const bool fade  = style.Color.a < 1 || style.EndColor.a < 1 ||
                       std::any_of(style.Stops.begin(), style.Stops.end(), [](const auto& s) { return s.Color.a < 1; });
    draw.Material = style.Material.IsValid() ? style.Material : fade ? RibbonBlendMaterialID() : SpriteLitMaterialID();
    // Standard ignores vertex colour by default. Use the same override block
    // for every ribbon, including those using a Standard material instance.
    static const auto tint =
        CreateRef<InstanceMaterialParameters>(InstanceMaterialParameters {{"VertexColorStrength", {1}, true, true, 1}});
    draw.Parameters  = tint;
    draw.ViewMode    = output.DebugMode;
    draw.LocalBounds = draw.WorldBounds = data.LocalBounds;
    draw.HasWorldBounds                 = true;
    draw.CastShadows                    = style.CastShadows;
    draw.EntityID                       = entity.GetUUID();
    auto& streams                       = m_Scene->m_Registry.get_or_emplace<RibbonStreams>(entt::entity(entity));
    auto& stream                        = isTrail ? streams.Trail : streams.Line;
    if (!stream || stream.use_count() > 1)
        stream = CreateRef<DynamicVertexStream>();
    stream->Data = std::move(data);
    ++stream->Version;
    draw.Mesh = MeshKey(stream);
    ribbons.emplace_back().Draw = std::move(draw);
};
for (auto h : m_Scene->m_Registry.view<LineComponent, TransformComponent>())
{
    Entity entity {h, m_Scene};
    auto&  line = entity.GetComponent<LineComponent>();
    if (!line.Emitting)
        continue;
    auto points = line.Points;
    if (!line.WorldSpace)
    {
        auto transform = m_Scene->GetWorldTransform(entity);
        for (auto& p : points)
            p = glm::vec3(transform * glm::vec4(p, 1));
    }
    submit(entity, line, points, line.Closed, false);
}
for (auto h : m_Scene->m_Registry.view<TrailComponent, TransformComponent>())
{
    Entity    entity {h, m_Scene};
    auto&     trail = entity.GetComponent<TrailComponent>();
    glm::mat4 transform(1);
    if (!trail.WorldSpace)
        if (auto parent = m_Scene->GetParent(entity))
            transform = m_Scene->GetWorldTransform(parent);
    std::vector<glm::vec3> points;
    points.reserve(trail.History.size());
    for (auto it = trail.History.rbegin(); it != trail.History.rend(); ++it)
        points.push_back(glm::vec3(transform * glm::vec4(it->Position, 1)));
    submit(entity, trail, points, false, true);
}
// D2b can take over the plain order comparison here for both components.
std::stable_sort(ribbons.begin(), ribbons.end(), [](const RibbonSubmission& a, const RibbonSubmission& b) {
    return a.Draw.RibbonOrder.value_or(0) < b.Draw.RibbonOrder.value_or(0);
});
