struct ScriptPictures
{
    struct Picture
    {
        std::string             Name;
        Ref<Asset>                   Asset;
        bool                         Game  = false;
        size_t                       Bytes = 0;
        std::string                  Creator;
        Ref<const MaterialDataAsset> Parent;
        std::map<uint32_t, AssetID>  Textures;
        std::vector<uint32_t>        Samplers;
        std::vector<Ref<MeshAsset>>  MeshPool;
    };
    struct Readback
    {
        AssetID                                        ID;
        Ref<const TextureAsset>                        Source;
        RenderHardware::Handle<RenderHardware::Buffer> Buffer;
        size_t                                         Bytes;
    };
    AssetManager*                     Assets = nullptr;
    std::weak_ptr<const int>          Lifetime;
    std::shared_ptr<RenderAssetCache> Cache;
    std::map<AssetID, Picture>        Items;
    MeshCalculation                   Calculation;
    std::map<uint64_t, Readback>      Reads;
    using Decode = std::variant<TextureData, AssetError>;
    std::map<uint64_t, std::future<Decode>> Jobs;
    std::vector<std::future<Decode>>        Cancelled;
    void Publish(Ref<Asset> asset, const char* name, uint64_t* words, size_t bytes, bool game, const char* creator)
    {
        auto id        = AssetID::Runtime();
        asset->assetID = id;
        Items[id]      = {name, asset, game, bytes, creator};
        Assets->PublishRuntime(asset);
        words[0] = id.GetSourceID().GetUUID();
        words[1] = id.GetLocalID();
    }
    static MaterialData InstanceData(const MaterialData& parent)
    {
        // Built-in sprite materials start without a binding recipe or any assigned maps.
        if (!parent.Bindings && parent.Shader == StandardShaderID() && parent.Textures.empty())
        {
            auto resolved = ResolveStandardMaterial(parent);
            if (auto* error = std::get_if<AssetError>(&resolved))
                throw std::invalid_argument(error->Message);
            return std::get<MaterialData>(std::move(resolved));
        }
        return parent;
    }
    void Rebind(Picture& item, Ref<const MaterialDataAsset> parent)
    {
        auto data = InstanceData(parent->GetData());
        for (const auto& [binding, texture] : item.Textures)
        {
            if (!data.Bindings)
            {
                if (binding < data.Textures.size())
                    data.Textures[binding].Texture = texture;
                continue;
            }
            auto& maps  = data.Bindings->Textures;
            auto  match = std::find_if(
                maps.begin(), maps.end(), [binding = binding](const auto& m) { return m.Binding == binding; });
            if (match != maps.end())
                data.Textures.at(match->TextureIndex).Texture = texture;
            else
            {
                maps.push_back({MaterialDescriptorSet, binding, 0, uint32_t(data.Textures.size())});
                data.Textures.push_back({uint32_t(MaterialTextureSemantic::Unknown), 0, texture});
            }
        }
        auto next               = CreateRef<MaterialDataAsset>(std::move(data));
        next->assetID           = item.Asset->assetID;
        next->RuntimeParameters = static_cast<MaterialDataAsset&>(*item.Asset).RuntimeParameters;
        Assets->PublishRuntime(next);
        item.Asset  = next;
        item.Parent = std::move(parent);
    }
    bool Release(AssetID id)
    {
        auto it = Items.find(id);
        if (it == Items.end())
            return false;
        if (!Lifetime.expired())
        {
            if (Cache && it->second.Asset->GetAssetType() == AssetType::Texture)
                Cache->ReleaseRuntimeTexture(id);
            Assets->ReleaseRuntime(id, it->second.Name);
        }
        for (auto read = Reads.begin(); read != Reads.end();)
            read = read->second.ID == id ? Reads.erase(read) : std::next(read);
        Items.erase(it);
        return true;
    }
    void WarnRenderTargets() const
    {
        for (auto& [id, item] : Items)
            if (item.Asset->GetAssetType() == AssetType::Texture &&
                static_cast<const TextureAsset&>(*item.Asset).Resident().RenderTexture && Log::GetCoreLogger())
                CORE_WARN("Scene released render texture '{}'", item.Name);
    }
    ~ScriptPictures()
    {
        WarnRenderTargets();
        while (!Items.empty())
            Release(Items.begin()->first);
    }
};

std::vector<RenderWorld::ScriptAssetInfo> RenderWorld::ScriptAssets() const
{
    std::vector<ScriptAssetInfo> result;
    if (Pictures)
        for (auto& [id, item] : Pictures->Items)
        {
            const auto type = item.Asset->GetAssetType();
            result.push_back({type == AssetType::Texture         ? "Texture" :
                              type == AssetType::Sprite          ? "Sprite" :
                              type == AssetType::Material        ? "Material" :
                              type == AssetType::SpriteAnimation ? "Animation" :
                                                                   "Mesh",
                              item.Name,
                              item.Creator,
                              item.Bytes});
        }
    return result;
}

void RefreshScriptMaterials(RenderWorld& world)
{
    auto& state = world.Pictures;
    if (!state || state->Lifetime.expired())
        return;
    // A cancelled await must not synchronously join the decoder on the scene thread.
    for (auto job = state->Cancelled.begin(); job != state->Cancelled.end();)
    {
        if (job->wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            ++job;
            continue;
        }
        job = state->Cancelled.erase(job);
    }
    for (auto& [id, item] : state->Items)
        if (item.Parent)
        {
            auto parent = state->Assets->Request<MaterialDataAsset>(item.Parent->assetID);
            if (parent.IsReady() && parent.Asset != item.Parent)
                state->Rebind(item, parent.Asset);
        }
}

void RenderWorld::RetirePicture(AssetID id)
{
    if (!Pictures || !Pictures->Release(id) || !m_Scene)
        return;
    auto& registry = m_Scene->m_Registry;
    for (auto h : registry.view<SpriteAnimatorComponent>())
    {
        auto& a = registry.get<SpriteAnimatorComponent>(h);
        if (!a.Asset.IsRuntime() || !a.Player)
            continue;
        if (auto result = Pictures->Assets->Preload(a.Asset); result.Error)
        {
            if (Log::GetCoreLogger())
                CORE_WARN("{}", result.Error->Message);
            a.Missing = id;
            a.Player.reset();
        }
    }
}

void RenderWorld::CollectScriptAssets(uint64_t* words, int count)
{
    if (!Pictures || !m_Scene)
        return;
    std::unordered_set<AssetID> live;
    auto                        mark = [&](AssetID id) {
        if (id.IsRuntime())
            live.insert(id);
    };
    auto& registry = m_Scene->m_Registry;
    for (auto h : registry.view<TilemapComponent>())
        mark(registry.get<TilemapComponent>(h).Material);
    for (auto h : registry.view<SpriteMaskComponent>())
    {
        const auto& mask = registry.get<SpriteMaskComponent>(h);
        mark(mask.Texture);
        mark(mask.Sprite);
    }
    for (auto h : registry.view<SpriteRendererComponent>())
    {
        auto& c = registry.get<SpriteRendererComponent>(h);
        mark(c.Texture);
        mark(c.Sprite);
        mark(c.Material);
    }
    for (auto h : registry.view<SpriteAnimatorComponent>())
    {
        auto& c = registry.get<SpriteAnimatorComponent>(h);
        mark(c.Asset);
        mark(c.TimelineSprite);
    }
    for (auto h : registry.view<MeshComponent>())
    {
        auto& c = registry.get<MeshComponent>(h);
        mark(c.Mesh);
        for (auto id : c.Materials)
            mark(id);
    }
    for (auto h : registry.view<EditableMeshComponent>())
        for (auto id : registry.get<EditableMeshComponent>(h).Materials)
            mark(id);
    for (auto h : registry.view<MeshColliderComponent>())
        mark(registry.get<MeshColliderComponent>(h).Shape.Mesh);
    for (auto h : registry.view<LineComponent>())
        mark(registry.get<LineComponent>(h).Material);
    for (auto h : registry.view<TrailComponent>())
        mark(registry.get<TrailComponent>(h).Material);
    for (auto h : registry.view<SpotLightComponent>())
        mark(registry.get<SpotLightComponent>(h).Cookie);
    for (auto h : registry.view<Light2DComponent>())
        mark(registry.get<Light2DComponent>(h).Sprite);
    for (auto h : registry.view<AreaLightComponent>())
        mark(registry.get<AreaLightComponent>(h).SourceTexture);
    for (auto h : registry.view<CameraComponent>())
        mark(registry.get<CameraComponent>(h).Output);
    for (auto h : registry.view<ParticleSystemComponent>())
        if (auto* system = m_Scene->GetVfxWorld().Find(Entity(h, m_Scene).GetUUID()))
        {
            mark(system->MaterialOverride);
            for (const auto& [name, value] : system->Parameters())
                if (value.Kind == Vfx::Type::Texture)
                    mark(value.Texture);
        }
    auto widgets = [&](auto& self, const std::vector<UIRuntimeWidget>& items) -> void {
        for (auto& widget : items)
        {
            mark(widget.Material());
            mark(widget.PictureID);
            mark(widget.VisualTexture);
            mark(widget.GamepadTexture);
            mark(widget.CursorTexture);
            self(self, widget.Children);
        }
    };
    for (auto h : registry.view<UIScreenComponent>())
        if (auto ui = GetUIInstance(Entity(h, m_Scene)))
            widgets(widgets, ui->Widgets());
    for (auto h : registry.view<UIWorldComponent>())
        if (auto ui = GetUIInstance(Entity(h, m_Scene), true))
            widgets(widgets, ui->Widgets());
    // Only forgotten handles arrive here. A live managed handle or a scene user
    // keeps its dependencies alive, but a discarded frame must release its atlas too.
    std::unordered_set<AssetID> forgotten;
    for (int i = 0; i + 1 < count; i += 2)
        forgotten.insert(Pictures->Assets->FromHandle(words[i], words[i + 1]));
    auto retained = [&](AssetID id) { return !forgotten.count(id) || live.count(id); };
    for (auto& [id, item] : Pictures->Items)
        if (item.Asset->GetAssetType() == AssetType::SpriteAnimation && retained(id))
            for (auto& movement : static_cast<SpriteAnimation&>(*item.Asset).Animations)
                for (auto& frame : movement.Frames)
                    mark(frame.Sprite);
    for (auto& [id, item] : Pictures->Items)
    {
        if (!retained(id))
            continue;
        auto& asset = *item.Asset;
        if (asset.GetAssetType() == AssetType::Sprite)
        {
            auto& sprite = static_cast<SpriteAsset&>(asset);
            mark(sprite.Texture);
            for (auto map : sprite.Maps)
                mark(map);
        }
        if (asset.GetAssetType() == AssetType::Material)
            for (auto& map : static_cast<MaterialDataAsset&>(asset).GetData().Textures)
                mark(map.Texture);
    }
    for (int i = 0; i + 1 < count; i += 2)
    {
        auto id = Pictures->Assets->FromHandle(words[i], words[i + 1]);
        if (!live.count(id) || !Pictures->Items.count(id))
        {
            Pictures->Release(id);
            words[i] = words[i + 1] = 0;
        }
    }
}

void RenderWorld::ReleaseScenePictures()
{
    if (!Pictures)
        return;
    Pictures->WarnRenderTargets();
    Pictures->Jobs.clear();
    for (auto it = Pictures->Items.begin(); it != Pictures->Items.end();)
    {
        auto current = it++;
        if (!current->second.Game)
            RetirePicture(current->first);
    }
}

#include "MadeAssets.inl"

// The scene ABI uses 64-bit words. Managed buffers stay pinned only for this call.
static uint64_t PictureOperation(Scene& scene, Entity entity, uint64_t op, const char* name, uint64_t* words, int count)
{
    if ((op == 60031 || op == 60032) && entity && words && count == 3)
    {
        if ((!words[1] && words[2]) || words[2] > INT32_MAX)
            return 0;
        RibbonStyle* target = nullptr;
        if (words[0] && entity.HasComponent<TrailComponent>())
            target = &entity.GetComponent<TrailComponent>();
        if (!words[0] && entity.HasComponent<LineComponent>())
            target = &entity.GetComponent<LineComponent>();
        if (!target)
            return 0;
        const size_t stride = op == 60031 ? 2 : 5;
        auto         data   = reinterpret_cast<const float*>(words[1]);
        float        last   = 0;
        for (size_t i = 0; i < words[2]; ++i)
        {
            auto key = data + i * stride;
            if (!(key[0] > last && key[0] < 1) || (stride == 2 && key[1] < 0))
                return 0;
            for (size_t j = 1; j < stride; ++j)
                if (!std::isfinite(key[j]))
                    return 0;
            last = key[0];
        }
        if (stride == 2)
        {
            target->WidthKeys.resize(words[2]);
            for (auto& key : target->WidthKeys)
            {
                key = {data[0], data[1]};
                data += 2;
            }
        }
        else
        {
            target->Stops.resize(words[2]);
            for (auto& key : target->Stops)
            {
                key = {data[0], {data[1], data[2], data[3], data[4]}};
                data += 5;
            }
        }
        return 1;
    }
    if (op == 60028)
    {
        scene.GetRenderWorld().Pictures.reset();
        return 1;
    }
    if (op == 60010)
    {
        scene.PictureOverride.reset();
        return 1;
    }
    if ((op == 60008 || op == 60009) && words && count == 10)
    {
        auto picture = scene.GetPicture();
        if (op == 60009)
        {
            picture.Mode          = PictureMode(words[0]);
            picture.Width         = uint32_t(words[1]);
            picture.Height        = uint32_t(words[2]);
            picture.Filter        = PictureFilter(words[3]);
            picture.UI            = PictureUI(words[4]);
            picture.Expand        = (words[5] & 1) != 0;
            picture.SnapSprites   = (words[5] & 2) != 0;
            picture.SnapCamera    = (words[5] & 4) != 0;
            picture.SnapText      = (words[5] & 8) != 0;
            picture.SnapParticles = (words[5] & 16) != 0;
            for (int i = 0; i < 4; ++i)
                std::memcpy(&picture.Bars[i], words + 6 + i, sizeof(float));
            if (!picture.Valid())
                return 0;
            scene.PictureOverride = picture;
        }
        else
        {
            words[0] = uint64_t(picture.Mode);
            words[1] = picture.Width;
            words[2] = picture.Height;
            words[3] = uint64_t(picture.Filter);
            words[4] = uint64_t(picture.UI);
            words[5] = picture.Expand | (picture.SnapSprites << 1) | (picture.SnapCamera << 2) |
                       (picture.SnapText << 3) | (picture.SnapParticles << 4);
            for (int i = 0; i < 4; ++i)
            {
                words[6 + i] = 0;
                std::memcpy(words + 6 + i, &picture.Bars[i], sizeof(float));
            }
        }
        return 1;
    }
    auto* assets = scene.GetAssetManager();
    if (!assets || !words || count < 2)
        return 0;
    auto& pictures = scene.GetRenderWorld().Pictures;
    if (!pictures || pictures->Lifetime.expired() || pictures->Assets != assets)
    {
        pictures           = std::make_shared<ScriptPictures>();
        pictures->Assets   = assets;
        pictures->Lifetime = assets->Lifetime();
    }
    auto& state = *pictures;
    if (op == 60029)
    {
        scene.GetRenderWorld().CollectScriptAssets(words, count);
        return 1;
    }
    if (op == 60011)
    {
        scene.GetRenderWorld().RetirePicture(assets->FromHandle(words[0], words[1]));
        return 1;
    }
    if (op >= 60011 && op <= 60039)
        return MadeAssetOperation(state, op, name, words, count);
    if (op == 60007 && count == 5)
    {
        auto material = assets->Request<MaterialDataAsset>(assets->FromHandle(words[0], words[1]));
        auto texture  = assets->FromHandle(words[2], words[3]);
        if (!material.IsReady() || !assets->GetLoaded<TextureAsset>(texture))
            return 0;
        auto data = material.Asset->GetData();
        if (words[4] >= data.Textures.size())
            return 0;
        data.Textures[size_t(words[4])].Texture = texture;
        auto instance                           = CreateRef<MaterialDataAsset>(std::move(data));
        auto id                                 = AssetID::Runtime();
        instance->assetID                       = id;
        assets->PublishRuntimeMaterial(instance);
        state.Items[id] = {"Render texture material", instance};
        words[0] = id.GetSourceID().GetUUID();
        words[1] = id.GetLocalID();
        return 1;
    }
    if (op == 60001 || op == 60002)
    {
        if (count != 5 || !words[2] || !words[3] || words[2] > 16384 || words[3] > 16384 || words[4] > 1)
            return 0;
        AssetID id = op == 60001 ? AssetID::Runtime() : assets->FromHandle(words[0], words[1]);
        if (op == 60002 && (!state.Items.count(id) || !assets->GetLoaded<TextureAsset>(id) ||
                            !assets->GetLoaded<TextureAsset>(id)->Resident().RenderTexture))
            return 0;
        RenderTextureSpecification spec;
        spec.Camera          = true;
        spec.OnlyWhenVisible = true;
        spec.Width           = uint32_t(words[2]);
        spec.Height          = uint32_t(words[3]);
        spec.Format          = RenderTextureFormat(words[4]);
        TextureData data;
        data.Width  = spec.Width;
        data.Height = spec.Height;
        data.ColorSpace =
            spec.Format == RenderTextureFormat::RGBA8SRGB ? TextureColorSpace::SRGB : TextureColorSpace::Linear;
        data.RenderTexture = spec;
        auto texture       = CreateRef<TextureAsset>(std::move(data));
        texture->assetID   = id;
        if (!state.Cache && RenderHardware::FindSharedDevice())
            state.Cache = Renderer::Acquire()->AcquireAssetCache(*assets);
        assets->PublishRuntimeTexture(texture);
        auto& item = state.Items[id];
        if (name)
            item.Name = name;
        item.Bytes   = size_t(spec.Width) * spec.Height * (spec.Format == RenderTextureFormat::RGBA16F ? 8 : 4);
        item.Creator = "RenderTexture";
        item.Asset = texture;
        words[0]   = id.GetSourceID().GetUUID();
        words[1]   = id.GetLocalID();
        return 1;
    }
    if (op == 60003)
    {
        auto id = assets->FromHandle(words[0], words[1]);
        return state.Release(id);
    }
    if (op == 60006)
    {
        auto found = state.Reads.find(words[0]);
        if (found == state.Reads.end())
            return 0;
        auto& read = found->second;
        if (read.Source != assets->GetLoaded<TextureAsset>(read.ID) || words[1] != read.Bytes)
        {
            state.Reads.erase(found);
            return 0;
        }
        if (!read.Buffer->IsReadbackReady())
            return 1;
        if (count != 3 || !words[2])
            return 0;
        // ReadPixelsAsync exposes top-first rows for both RGBA8 and half-float pictures.
        const auto   bytes    = read.Buffer->Read(0, read.Bytes);
        const size_t height   = read.Source->Resident().RenderTexture->Height;
        const size_t rowBytes = read.Bytes / height;
        auto*        output   = reinterpret_cast<unsigned char*>(words[2]);
        for (size_t y = 0; y < height; ++y)
            std::memcpy(output + y * rowBytes, bytes.data() + (height - 1 - y) * rowBytes, rowBytes);
        state.Reads.erase(found);
        return 2;
    }
    if (!RenderHardware::FindSharedDevice())
        return 0;
    auto renderer = Renderer::Acquire();
    if (!state.Cache)
        state.Cache = renderer->AcquireAssetCache(*assets);
    if (op == 60004 && entity && entity.HasComponent<CameraComponent>())
    {
        CameraPass                              pass {entity.GetUUID(),
                                                      entity.GetComponent<TagComponent>().Tag,
                                                      entity.GetComponent<CameraComponent>(),
                                                      scene.GetWorldTransform(entity)};
        std::optional<std::unordered_set<UUID>> objects;
        std::optional<uint32_t>                 layers;
        if (words[0] == 1)
            layers = uint32_t(words[1]);
        if (words[0] == 2)
        {
            objects.emplace();
            for (int i = 2; i < count; ++i)
                objects->insert(UUID(words[i]));
        }
        return renderer->CaptureCamera(
            scene.GetRenderWorld(), pass, state.Cache, layers, std::move(objects), float(scene.Clock.Seconds));
    }
    if (op == 60005)
    {
        auto id     = assets->FromHandle(words[0], words[1]);
        auto source = assets->GetLoaded<TextureAsset>(id);
        if (!source || !source->Resident().RenderTexture)
            return 0;
        auto image = state.Cache->GetTextureResource(id);
        if (!image)
            return 0;
        const auto&  desc = image->GetDesc();
        const size_t bytes =
            size_t(desc.Width) * desc.Height * (desc.PixelFormat == RenderHardware::Format::RGBA16Float ? 8 : 4);
        auto device = renderer->GetDevice();
        auto buffer = device->CreateBuffer(
            {bytes, RenderHardware::BufferUsage::CopyDestination, RenderHardware::MemoryUsage::Readback});
        auto commands = device->CreateCommandList();
        commands->CopyTextureToBuffer(image, {}, buffer);
        device->Submit(commands);
        static std::atomic<uint64_t> nextTicket {0};
        words[0] = ++nextTicket;
        words[1] = bytes;
        state.Reads.emplace(words[0], ScriptPictures::Readback {id, source, buffer, bytes});
        return 1;
    }
    return 0;
}
