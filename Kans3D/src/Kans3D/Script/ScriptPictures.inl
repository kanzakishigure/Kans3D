struct ScriptPictures
{
    struct Picture
    {
        std::string             Name;
        Ref<const TextureAsset> Asset;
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
    std::map<uint64_t, Readback>      Reads;
    std::vector<AssetID>              Materials;
    ~ScriptPictures()
    {
        if (!Lifetime.expired())
            for (const auto& id : Materials)
                Assets->Unload(id);
        for (const auto& [id, item] : Items)
        {
            if (Log::GetCoreLogger())
                CORE_WARN("Scene released render texture '{}'", item.Name);
            if (!Lifetime.expired())
            {
                if (Cache)
                    Cache->ReleaseRuntimeTexture(id);
                Assets->Unload(id);
            }
        }
    }
};

// The scene ABI uses 64-bit words. Managed buffers stay pinned only for this call.
static uint64_t PictureOperation(Scene& scene, Entity entity, uint64_t op, const char* name, uint64_t* words, int count)
{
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
        auto id                                 = AssetID(SourceAssetID::Generate(), 1);
        instance->assetID                       = id;
        assets->PublishRuntimeMaterial(instance);
        state.Materials.push_back(id);
        words[0] = id.GetSourceID().GetUUID();
        words[1] = id.GetLocalID();
        return 1;
    }
    if (op == 60001 || op == 60002)
    {
        if (count != 5 || !words[2] || !words[3] || words[2] > 16384 || words[3] > 16384 || words[4] > 1)
            return 0;
        AssetID id = op == 60001 ? AssetID(SourceAssetID::Generate(), 1) : assets->FromHandle(words[0], words[1]);
        if (op == 60002 && !state.Items.count(id))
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
        item.Asset = texture;
        words[0]   = id.GetSourceID().GetUUID();
        words[1]   = id.GetLocalID();
        return 1;
    }
    if (op == 60003)
    {
        auto id = assets->FromHandle(words[0], words[1]);
        if (!state.Items.erase(id))
            return 0;
        if (state.Cache)
            state.Cache->ReleaseRuntimeTexture(id);
        assets->Unload(id);
        return 1;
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
        auto bytes = read.Buffer->Read(0, read.Bytes);
        std::memcpy(reinterpret_cast<void*>(words[2]), bytes.data(), read.Bytes);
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
