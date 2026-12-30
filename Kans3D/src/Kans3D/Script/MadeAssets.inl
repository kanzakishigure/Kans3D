// Publish an immutable revision only after every range has been checked. Render
// commands and physics jobs already using the preceding revision keep their refs.
static uint64_t MadeMeshOperation(ScriptPictures& state, uint64_t op, const char* name, uint64_t* w, AssetID id)
{
    static_assert(sizeof(MeshVertexData) == 64);
    auto item = state.Items.find(id);
    if (op != 60023 && (item == state.Items.end() || item->second.Asset->GetAssetType() != AssetType::StaticMesh))
        return 0;
    if (!w[2] || !w[3] || w[3] > INT32_MAX)
        return 0;
    auto           vertices = reinterpret_cast<const MeshVertexData*>(w[2]);
    Ref<MeshAsset> asset;
    if (op != 60023)
        for (auto& slot : item->second.MeshPool)
            if (slot.use_count() == 1 && slot->Reusable())
            {
                asset = slot;
                break;
            }
    if (!asset)
        asset = CreateRef<MeshAsset>(MeshData {});
    auto&          mesh       = asset->UnpublishedGeometry();
    auto           previous   = op == 60023 ? nullptr : static_cast<const MeshAsset*>(item->second.Asset.get());
    const uint64_t oldVersion = asset->Revision;
    asset->Revision           = 0; // Failed edits must be recopied before the next publication.
    asset->ChangedCount       = 0;
    if (op == 60030)
    {
        if (w[3] != previous->GetGeometry().Vertices.size())
            return 0;
        mesh             = previous->GetGeometry();
        auto coordinates = reinterpret_cast<const glm::vec2*>(w[2]);
        for (size_t i = 0; i < w[3]; ++i)
            if (!std::isfinite(coordinates[i].x) || !std::isfinite(coordinates[i].y))
                return 0;
        asset->UV1.assign(coordinates, coordinates + w[3]);
    }
    else if (op == 60025)
    {
        const auto& original = static_cast<const MeshAsset&>(*item->second.Asset).GetGeometry();
        if (w[4] > original.Vertices.size() || w[3] > original.Vertices.size() - w[4])
            return 0;
        if (oldVersion && oldVersion + 1 == previous->Revision && previous->ChangedCount)
            std::copy_n(original.Vertices.begin() + previous->FirstChanged,
                        previous->ChangedCount,
                        mesh.Vertices.begin() + previous->FirstChanged);
        else
            mesh = original;
        asset->UV1          = previous->UV1;
        asset->FirstChanged = uint32_t(w[4]);
        asset->ChangedCount = w[8] ? 0 : uint32_t(w[3]);
        std::memcpy(mesh.Vertices.data() + w[4], vertices, w[3] * sizeof(MeshVertexData));
    }
    else
    {
        if (!name || !*name || !w[4] || !w[5] || w[5] > INT32_MAX || w[5] % 3 ||
            w[3] * 64 + w[5] * 4 + 56 > 512ull * 1024 * 1024 || w[7] > 1000000 || (w[7] && !w[6]))
            return 0;
        mesh.SmoothNormals.clear();
        mesh.Sections.clear();
        mesh.MaterialSlots.clear();
        asset->UV1.clear();
        mesh.Vertices.resize(w[3]);
        std::memcpy(mesh.Vertices.data(), vertices, w[3] * sizeof(MeshVertexData));
        auto indices = reinterpret_cast<const uint32_t*>(w[4]);
        mesh.Indices.assign(indices, indices + w[5]);
        if (std::any_of(mesh.Indices.begin(), mesh.Indices.end(), [&](uint32_t index) { return index >= w[3]; }))
            return 0;
        if (!w[7])
            BuildSingleSection(mesh);
        else
        {
            auto     counts = reinterpret_cast<const uint32_t*>(w[6]);
            uint32_t start  = 0;
            for (uint32_t i = 0; i < w[7]; ++i)
            {
                if (!counts[i] || counts[i] % 3 || counts[i] > w[5] - start)
                    return 0;
                mesh.Sections.push_back({start, counts[i], i, {}});
                start += counts[i];
            }
            mesh.MaterialSlots.resize(w[7]);
        }
    }
    if (op != 60030)
    {
        mesh.LocalBounds = {};
        for (auto& section : mesh.Sections)
        {
            section.LocalBounds = {};
            for (size_t i = section.FirstIndex; i < section.FirstIndex + section.IndexCount; ++i)
            {
                const auto& p = mesh.Vertices[mesh.Indices[i]].Position;
                section.LocalBounds.Expand(glm::vec3(p[0], p[1], p[2]));
            }
            mesh.LocalBounds.Expand(section.LocalBounds);
        }
        if (w[9])
        {
            std::memcpy(&mesh.LocalBounds, reinterpret_cast<const void*>(w[9]), sizeof(Bounds));
            for (auto& section : mesh.Sections)
                section.LocalBounds = mesh.LocalBounds;
        }
        if (std::holds_alternative<AssetError>(ValidateMeshData(mesh)))
            return 0;
        if (w[8] & 1)
        {
            GenerateSmoothNormals(mesh, state.Calculation);
            for (size_t i = 0; i < mesh.Vertices.size(); ++i)
                mesh.Vertices[i].Normal = mesh.SmoothNormals[i];
        }
        if (w[8] & 2)
            GenerateMeshTangents(mesh, state.Calculation);
        if (w[8] && std::holds_alternative<AssetError>(ValidateMeshData(mesh)))
            return 0;
    }
    size_t bytes    = asset->UV1.size() * sizeof(glm::vec2) + mesh.Vertices.size() * sizeof(MeshVertexData) +
                      mesh.Indices.size() * sizeof(uint32_t) + mesh.SmoothNormals.size() * sizeof(std::array<float, 3>);
    asset->Revision = previous ? previous->Revision + 1 : 1;
    if (op == 60023)
    {
        state.Publish(asset, name, w, bytes, w[10] != 0, "Mesh");
        state.Items.at(asset->assetID).MeshPool.push_back(asset);
    }
    else
    {
        auto& pool = item->second.MeshPool;
        if (asset.use_count() == 1)
            pool.push_back(asset);
        pool.erase(std::remove_if(pool.begin(),
                                  pool.end(),
                                  [](const auto& slot) { return slot.use_count() == 1 && !slot->Reusable(); }),
                   pool.end());
        asset->assetID = id;
        state.Assets->PublishRuntime(asset);
        item->second.Asset = asset;
        item->second.Bytes = bytes;
    }
    return 1;
}

static uint64_t MadeAssetOperation(ScriptPictures& state, uint64_t op, const char* name, uint64_t* w, int count)
{
    auto& assets = *state.Assets;
    auto  id     = assets.FromHandle(w[0], w[1]);
    if (op == 60017 || op == 60018)
    {
        auto it = state.Items.find(id);
        if (it == state.Items.end())
            return 0;
        if (op == 60017 && name)
            it->second.Creator = name;
        return 1;
    }
    if (op == 60019)
    {
        auto job = state.Jobs.find(w[0]);
        if (job == state.Jobs.end())
            return 0;
        state.Cancelled.push_back(std::move(job->second));
        state.Jobs.erase(job);
        return 1;
    }
    if (op == 60012 && count == 8)
    {
        auto it = state.Items.find(id);
        if (it == state.Items.end() || it->second.Asset->GetAssetType() != AssetType::Texture)
            return 0;
        for (int i = 2; i < 6; ++i)
            if (w[i] > UINT32_MAX)
                return 0;
        auto& image = static_cast<TextureAsset&>(*it->second.Asset);
        if (image.Resident().Format == TexturePixelFormat::RGBA32Float)
        {
            if (!w[6] || w[4] > image.Resident().Width || w[5] > image.Resident().Height || w[7] != w[4] * w[5] * 16)
                return 0;
            auto bytes = reinterpret_cast<const std::byte*>(w[6]);
            for (size_t pos = 0; pos < w[7]; pos += sizeof(float))
            {
                float value;
                std::memcpy(&value, bytes + pos, sizeof(value));
                if (!std::isfinite(value))
                    return 0;
            }
        }
        return image.WritePixels(
            uint32_t(w[2]), uint32_t(w[3]), uint32_t(w[4]), uint32_t(w[5]), reinterpret_cast<const void*>(w[6]), w[7]);
    }
    if (((op >= 60023 && op <= 60025) || op == 60030) && count == 12)
        return MadeMeshOperation(state, op, name, w, id);
    if (op == 60020 && count == 3 && name && *name)
    {
        auto parent = assets.Request<MaterialDataAsset>(id);
        if (!parent.IsReady() || parent.Asset->RuntimeParameters)
            return 0;
        auto material = CreateRef<MaterialDataAsset>(ScriptPictures::InstanceData(parent.Asset->GetData()));
        material->RuntimeParameters = CreateRef<InstanceMaterialParameters>();
        state.Publish(material, name, w, sizeof(MaterialDataAsset), w[2] != 0, "Material");
        auto& entry  = state.Items.at(material->assetID);
        entry.Parent = parent.Asset;
        auto& data   = material->GetData();
        // Preserve existing slot numbers, then append unassigned shader samplers.
        if (data.Bindings)
        {
            entry.Samplers.resize(data.Textures.size());
            for (auto& map : data.Bindings->Textures)
                entry.Samplers.at(map.TextureIndex) = map.Binding;
            auto shader = IsStandardShader(data.Shader) ? GetStandardShaderAsset() :
                                                          assets.GetLoaded<ShaderDataAsset>(data.Shader);
            if (shader)
                for (auto& r : MaterialShaderResources(shader->GetData().Reflection))
                    if (r.Kind == ShaderBindingKind::CombinedImageSampler && r.Name != "kans_SpriteImage" &&
                        std::find(entry.Samplers.begin(), entry.Samplers.end(), r.Binding) == entry.Samplers.end())
                        entry.Samplers.push_back(r.Binding);
        }
        else
            for (uint32_t i = 0; i < data.Textures.size(); ++i)
                entry.Samplers.push_back(i);
        return 1;
    }
    if ((op == 60021 || op == 60022) && count == 5)
    {
        auto it = state.Items.find(id);
        if (it == state.Items.end() || !it->second.Parent)
            return 0;
        auto& item = it->second;
        if (op == 60022)
        {
            auto texture = assets.FromHandle(w[3], w[4]);
            if (w[2] >= item.Samplers.size() || !assets.Request<TextureAsset>(texture).IsReady())
                return 0;
            const auto binding = item.Samplers[w[2]];
            if (auto found = item.Textures.find(binding); found == item.Textures.end() || found->second != texture)
            {
                item.Textures[binding] = texture;
                state.Rebind(item, item.Parent);
            }
            return 1;
        }
        if (!name || !*name || !w[2] || w[3] < 1 || w[3] > 4)
            return 0;
        std::array<float, 4> values {};
        std::memcpy(values.data(), reinterpret_cast<const void*>(w[2]), w[3] * sizeof(float));
        for (float v : values)
            if (!std::isfinite(v))
                return 0;
        auto& instance = static_cast<MaterialDataAsset&>(*item.Asset);
        auto& params   = *instance.RuntimeParameters;
        for (auto& param : params)
            if (param.Parameter == name)
            {
                if (param.Value == values && param.Width == w[3])
                    return 1;
                ++instance.ParameterRevision;
                param.Value = values;
                param.Width = uint8_t(w[3]);
                return 1;
            }
        params.push_back({name, values, true, true, uint8_t(w[3])});
        ++instance.ParameterRevision;
        return 1;
    }
    if (!name || !*name)
        return 0;
    if ((op == 60013 || op == 60014 || op == 60015) && count == 11)
    {
        TextureData data;
        if (op == 60013)
        {
            if (!w[2] || !w[3] || w[2] > 16384 || w[3] > 16384 || w[4] > 3)
                return 0;
            data.Width      = uint32_t(w[2]);
            data.Height     = uint32_t(w[3]);
            data.Format     = w[4] == 2 ? TexturePixelFormat::R8 :
                              w[4] == 3 ? TexturePixelFormat::RGBA32Float :
                                          TexturePixelFormat::RGBA8;
            data.ColorSpace = w[4] == 0 ? TextureColorSpace::SRGB : TextureColorSpace::Linear;
            if (data.Format == TexturePixelFormat::R8)
                data.AlphaMode = TextureAlphaMode::Opaque;
            auto bytes = TextureMipByteSize(data, 0);
            if (!std::holds_alternative<uint64_t>(bytes))
                return 0;
            data.Mips.emplace_back().Pixels.resize(std::get<uint64_t>(bytes));
        }
        else if (op == 60014)
        {
            if (!w[2] || !w[3] || w[3] > INT32_MAX)
                return 0;
            auto first = reinterpret_cast<const std::byte*>(w[2]);
            auto job   = [bytes = std::vector<std::byte>(first, first + w[3])]() {
                if (bytes.size() >= 12 && std::memcmp(bytes.data(), "RIFF", 4) == 0 &&
                    std::memcmp(bytes.data() + 8, "WEBP", 4) == 0)
                    return DecodeWebPicture(bytes);
                TextureImportSettings settings;
                settings.GenerateMips = false;
                return ParseTextureBytes("picture.png", bytes, settings);
            };
            if (w[4])
            {
                w[0] = SourceAssetID::Generate().GetUUID();
                state.Jobs.emplace(w[0], std::async(std::launch::async, std::move(job)));
                return 2;
            }
            auto result = job();
            if (auto error = std::get_if<AssetError>(&result))
            {
                CORE_ERROR("{}: {}", name, error->Message);
                return 0;
            }
            data = std::move(std::get<TextureData>(result));
        }
        else
        {
            auto job = state.Jobs.find(w[0]);
            if (job == state.Jobs.end())
                return 0;
            if (job->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return 2;
            auto future = std::move(job->second);
            state.Jobs.erase(job);
            auto result = future.get();
            if (auto error = std::get_if<AssetError>(&result))
            {
                CORE_ERROR("{}: {}", name, error->Message);
                return 0;
            }
            data = std::move(std::get<TextureData>(result));
        }
        if (w[6] > 1 || w[7] > 2)
            return 0;
        data.Filter = TextureFilter(w[6]);
        data.Wrap   = TextureWrap(w[7]);
        if (w[5])
        {
            auto chain = GenerateTextureMips(data);
            if (!std::holds_alternative<TextureData>(chain))
                return 0;
            data = std::move(std::get<TextureData>(chain));
        }
        size_t bytes = 0;
        for (auto& level : data.Mips)
            bytes += level.Pixels.size();
        w[2] = data.Width;
        w[3] = data.Height;
        state.Publish(CreateRef<TextureAsset>(std::move(data)), name, w, bytes, w[8] != 0, "Texture");
        return 1;
    }
    if (op == 60027 && count == 8)
    {
        auto source = assets.GetLoaded<TextureAsset>(id);
        if (!source || (!id.IsRuntime() && !source->Resident().Readable) || source->Resident().RenderTexture)
            return 0;
        auto data = &source->GetData();
        if (data->Kind != TextureKind::Texture2D || !w[4] || !w[5] || w[2] >= data->Width || w[3] >= data->Height ||
            w[4] > data->Width - w[2] || w[5] > data->Height - w[3])
            return 0;
        std::variant<TextureData, AssetError> decoded;
        if (IsBlockCompressed(data->Format))
        {
            decoded = DecodeTextureBlocks(*data, 1);
            data    = std::get_if<TextureData>(&decoded);
            if (!data)
                return 0;
        }
        TextureData copy;
        copy.Width      = uint32_t(w[4]);
        copy.Height     = uint32_t(w[5]);
        copy.Format     = data->Format;
        copy.ColorSpace = data->ColorSpace;
        copy.Filter     = data->Filter;
        copy.Wrap       = data->Wrap;
        copy.Usage      = data->Usage;
        copy.AlphaMode  = data->AlphaMode;
        size_t stride   = TexturePixelBlockBytes(copy.Format);
        auto&  pixels   = copy.Mips.emplace_back().Pixels;
        size_t bytes    = stride * copy.Width * copy.Height;
        pixels.resize(bytes);
        for (size_t y = 0; y < copy.Height; ++y)
        {
            size_t row = data->Origin == TextureOrigin::TopLeft ? w[3] + y : data->Height - 1 - w[3] - y;
            std::memcpy(pixels.data() + y * stride * copy.Width,
                        data->Mips[0].Pixels.data() + (row * data->Width + w[2]) * stride,
                        stride * copy.Width);
        }
        state.Publish(CreateRef<TextureAsset>(std::move(copy)), name, w, bytes, w[6] != 0, "Region");
        w[2] = w[4];
        w[3] = w[5];
        return 1;
    }
    if (op == 60026 && count == 6 && w[2] && w[3] && w[3] <= INT32_MAX)
    {
        auto  library  = CreateRef<SpriteAnimation>();
        auto& movement = library->Animations.emplace_back();
        movement.Name  = name;
        std::memcpy(&movement.Rate, w + 4, sizeof(double));
        if (!std::isfinite(movement.Rate) || movement.Rate <= 0)
            return 0;
        auto handles = reinterpret_cast<const uint64_t*>(w[2]);
        for (size_t i = 0; i < w[3]; ++i)
        {
            auto sprite = assets.FromHandle(handles[2 * i], handles[2 * i + 1]);
            if (!assets.GetLoaded<SpriteAsset>(sprite))
                return 0;
            movement.Frames.push_back({sprite});
        }
        state.Publish(library, name, w, sizeof(SpriteAnimation) + w[3] * sizeof(SpriteFrame), w[5] != 0, "Animation");
        return 1;
    }
    if (op == 60016 && (count == 10 || count == 14))
    {
        auto source = assets.GetLoaded<TextureAsset>(id);
        if (!source || source->Resident().RenderTexture || !w[6])
            return 0;
        auto& data = source->Resident();
        auto  rect = reinterpret_cast<const float*>(w[6]);
        if (!w[4] || !w[5] || w[2] >= data.Width || w[3] >= data.Height || w[4] > data.Width - w[2] ||
            w[5] > data.Height - w[3] || !(rect[2] > 0))
            return 0;
        for (int i = 0; i < 7; ++i)
            if (!std::isfinite(rect[i]) || (i >= 3 && rect[i] < 0))
                return 0;
        if (rect[3] + rect[5] > float(w[4]) || rect[4] + rect[6] > float(w[5]))
            return 0;
        auto sprite = CreateRef<SpriteAsset>();
        if (count == 14)
            for (int i = 0; i < 3; ++i)
            {
                if (!w[8 + 2 * i] && !w[9 + 2 * i])
                    continue;
                auto        map     = assets.FromHandle(w[8 + 2 * i], w[9 + 2 * i]);
                auto        image   = assets.GetLoaded<TextureAsset>(map);
                const auto* logical = !image          ? nullptr :
                                      image->Ranges() ? &image->Ranges()->Layout.Metadata :
                                                        &image->Resident();
                if (!logical || logical->RenderTexture || logical->Kind != TextureKind::Texture2D ||
                    logical->Width != data.Width || logical->Height != data.Height)
                {
                    CORE_ERROR("{} needs secondary pictures the same size as the sprite sheet", name);
                    return 0;
                }
                sprite->Maps[i] = map;
            }
        sprite->Texture       = id;
        sprite->Picture       = {data.Width, data.Height};
        sprite->Region.Name   = name;
        sprite->Region.Rect   = glm::uvec4(w[2], w[3], w[4], w[5]);
        sprite->Region.Pivot  = {rect[0], rect[1]};
        sprite->PixelsPerUnit = rect[2];
        sprite->Region.Border = {rect[3], rect[4], rect[5], rect[6]};
        state.Publish(sprite, name, w, sizeof(SpriteAsset), w[7] != 0, "Sprite");
        return 1;
    }
    return 0;
}
