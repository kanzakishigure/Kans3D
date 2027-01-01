#include "kspch.h"
#include <glm/gtc/packing.hpp>
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Core/Application.h"
#include "Kans3D/RHI/ProfileSubmission.h"
#include "Kans3D/Renderer/Geometry/OcclusionMap.h"
#include "Kans3D/Renderer/RayTracing/RayTracingScene.h"
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/VFX/VfxWorld.h"
#include "DynamicGI.h"

namespace Kans
{
    namespace RH  = RenderHardware;
    using Image3D = RH::Handle<RH::Texture>;

    IrradianceGrid::IrradianceGrid(const IrradianceVolumeComponent& p, glm::mat4 transform, uint32_t limit) :
        Basis(transform), Extents(p.Extents)
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            float scale = (std::max)(1e-6f, glm::length(glm::vec3(Basis[axis])));
            Basis[axis] /= scale;
            Extents[axis] *= scale;
        }
        // Centre the lattice, with at most half a cell unused at either end.
        auto fits = [&](float step) {
            auto cells = glm::floor(2.f * Extents / step) + 1.f;
            if (cells.x > 2048 || cells.y > 2048 || cells.z > (p.SHOrder == IrradianceOrder::L2 ? 292 : 682))
                return false;
            Size = glm::ivec3(cells);
            return uint64_t(Size.x) * Size.y * Size.z <= (std::max)(1u, limit);
        };
        Spacing = (std::max)(.001f, p.ProbeSpacing);
        if (!fits(Spacing))
        {
            float lower = Spacing, upper = 3.f * (std::max)({Extents.x, Extents.y, Extents.z});
            for (int i = 0; i < 32; ++i)
            {
                float mid = .5f * (lower + upper);
                if (fits(mid))
                    upper = mid;
                else
                    lower = mid;
            }
            Spacing = upper;
            fits(Spacing);
        }
    }
    glm::vec3 IrradianceGrid::Position(uint32_t index) const
    {
        glm::vec3 cell(index % Size.x, index / Size.x % Size.y, index / (Size.x * Size.y));
        return Basis * glm::vec4((cell - .5f * (glm::vec3(Size) - 1.f)) * Spacing, 1);
    }

    std::vector<RH::CommandList::CopyRegion> DynamicGIStorage::ClearRegions(std::vector<uint32_t>& clear,
                                                                            uint32_t resetCount)
    {
        std::vector<RH::CommandList::CopyRegion> result {{0, 0, sizeof(Header) + size_t(resetCount) * 16}};
        if (resetCount)
            return result;
        std::sort(clear.begin(), clear.end());
        for (auto id : clear)
        {
            const size_t offset = sizeof(Header) + size_t(id) * 16;
            auto& last = result.back();
            if (offset == last.To + last.Bytes)
                last.Bytes += 16;
            else if (offset > last.To + last.Bytes)
                result.push_back({sizeof(Header), offset, 16});
        }
        return result;
    }

    void DynamicGIStorage::CollectClears(bool updateComponents, std::vector<uint32_t>& clear)
    {
        KANS_PROFILE_SCOPE("Irradiance probe invalidation");
        const bool rebuild = Reset || Cells.size() != Inactive.size();
        Cells.resize(Inactive.size());
        Positions.resize(Inactive.size());
        for (const auto& g : Grids)
        {
            const auto& grid = g.Lattice;
            const auto size = grid.Size;
            const auto base = Data.Volumes[g.Slot].SlotPriority.z;
            const auto shift = glm::ivec3(glm::round(glm::vec3(grid.Basis[3]) / grid.Spacing));
            auto index = [&](glm::ivec3 p) {
                return uint32_t(p.x + size.x * (p.y + size.y * p.z));
            };
            auto physical = [&](glm::ivec3 p) {
                return base + index(g.Id ? p : ((p + shift) % size + size) % size);
            };
            if (rebuild || g.Scroll != glm::ivec3(0) || Cells[base].w != g.Slot)
            {
                for (uint32_t i = 0; i < grid.Count(); ++i)
                {
                    glm::ivec3 p(i % size.x, i / size.x % size.y, i / (size.x * size.y));
                    const auto id = physical(p);
                    Cells[id] = {p, g.Slot};
                    Positions[id] = grid.Position(i);
                    const auto old = p + g.Scroll;
                    if (!g.Id && (glm::any(glm::lessThan(old, glm::ivec3(0))) ||
                                  glm::any(glm::greaterThanEqual(old, size))))
                    {
                        clear.push_back(id);
                        Inactive[id] = 0;
                    }
                }
            }
            if (Changes.empty() || (g.Id && !updateComponents))
                continue;
            const auto inverse = glm::inverse(grid.Basis);
            const float reach = 2.2f * grid.Spacing;
            const auto center = .5f * (glm::vec3(size) - 1.f);
            for (const auto& box : Changes)
            {
                glm::ivec3 lower(0), upper(size);
                if (box.IsValid())
                {
                    auto local = Bounds {box.Min - reach, box.Max + reach}.Transformed(inverse);
                    if (local.IsValid())
                    {
                        lower = glm::ivec3(glm::clamp(glm::floor(local.Min / grid.Spacing + center),
                                                     glm::vec3(0), glm::vec3(size)));
                        upper = glm::ivec3(glm::clamp(glm::ceil(local.Max / grid.Spacing + center) + 1.f,
                                                     glm::vec3(0), glm::vec3(size)));
                    }
                }
                for (int z = lower.z; z < upper.z; ++z)
                    for (int y = lower.y; y < upper.y; ++y)
                        for (int x = lower.x; x < upper.x; ++x)
                        {
                            const auto id = physical({x, y, z});
                            if (!Inactive[id])
                                continue;
                            const auto& p = Positions[id];
                            if (!box.IsValid() || glm::distance(p, glm::clamp(p, box.Min, box.Max)) <= reach)
                            {
                                Inactive[id] = 0;
                                clear.push_back(id);
                            }
                        }
            }
        }
    }

    RadianceProbe Renderer::ProjectIrradiance(const Image3D& source)
    {
        if (!m_ProjectSH)
        {
            const auto& data = Shaders::Irradiance().Product();
            if (auto error = std::get_if<AssetError>(&data))
                throw std::runtime_error(error->Message);
            auto layout = m_Device->CreateBindGroupLayout(
                {0, {{0, RH::BindingType::CombinedTextureSampler}, {1, RH::BindingType::StorageBuffer}}});
            m_ProjectSH = m_Device->CreateComputePipeline(
                {m_Device->CreateShader(std::get<ShaderData>(data)), {layout}, 0, "Irradiance volume SH projection"});
        }
        glm::vec4        values[10];
        constexpr size_t bytes  = sizeof(values);
        auto             output = m_Device->CreateBuffer(
            {bytes, RH::BufferUsage::Storage | RH::BufferUsage::CopySource, RH::MemoryUsage::DeviceLocal});
        auto read     = m_Device->CreateBuffer({bytes, RH::BufferUsage::CopyDestination, RH::MemoryUsage::Readback});
        auto commands = m_Device->CreateCommandList();
        commands->BindComputePipeline(m_ProjectSH);
        commands->BindGroup(m_Device->CreateBindGroup(
            {m_ProjectSH->GetDesc().GroupLayouts[0], {{0, {}, 0, 0, source, m_Device->CreateSampler()}, {1, output}}}));
        commands->Dispatch(1);
        commands->CopyBuffer(output, 0, read, 0, bytes);
        RH::QueueGraphCommands(*m_Device, commands, "Irradiance volume SH projection");
        m_Device->WaitIdle();
        auto raw = read->Read(0, bytes);
        std::memcpy(values, raw.data(), bytes);
        RadianceProbe result;
        for (int i = 0; i < 9; ++i)
            result.SH[i] = values[i];
        result.BackFaces = values[9].x;
        return result;
    }

    IrradianceBake Renderer::BeginIrradianceBake(RenderWorld& world, UUID id)
    {
        world.Synchronize(true);
        auto settings = world.Settings.IrradianceVolumes;
        if (settings.Enabled)
            for (auto& v : world.CollectVolumes())
                if (v.Id == id && v.Settings.Mode == IrradianceVolumeMode::Baked)
                {
                    IrradianceBake bake {id,
                                         v.Settings,
                                         {v.Settings, v.Transform, settings.MaxProbesPerVolume},
                                         v.Settings.Signature(v.Transform),
                                         {},
                                         {}};
                    // Pin the last complete generation once. A rebake can add one bounce,
                    // but cannot read its own in-progress samples or a mid-bake reimport.
                    if (v.Settings.Baked.IsValid() && v.Settings.BakeSignature == bake.Signature &&
                        world.GetAssetManager())
                    {
                        auto old = world.GetAssetManager()->Load<TextureAsset>(v.Settings.Baked);
                        if (auto asset = std::get_if<Ref<const TextureAsset>>(&old))
                            bake.Previous = *asset;
                    }
                    return bake;
                }
        throw std::invalid_argument("Irradiance volume unavailable");
    }
    bool Renderer::AdvanceIrradianceBake(RenderWorld& world, IrradianceBake& bake, const RenderView* parent)
    {
        auto settings = world.Settings.IrradianceVolumes;
        if (!settings.Enabled)
            throw std::invalid_argument("Irradiance volumes disabled");
        auto start = RenderClockMilliseconds();
        for (uint32_t i = 0; i < settings.BakeProbesPerFrame && bake.Samples.size() < bake.Grid.Count(); ++i)
        {
            RH::TextureDesc desc;
            desc.Width = desc.Height = bake.Settings.CaptureResolution;
            desc.Dimension           = RH::TextureDimension::Cube;
            desc.PixelFormat         = RH::Format::RGBA16Float;
            desc.Usage               = RH::TextureUsage::Sampled | RH::TextureUsage::Storage;
            desc.DebugName           = "Irradiance volume capture";
            auto cube                = m_Device->CreateTexture(desc);
            auto position            = bake.Grid.Position(uint32_t(bake.Samples.size()));
            for (uint32_t face = 0; face < 6; ++face)
                CaptureProbeFace(world, bake.Id, position, .01f, cube, face, parent, true, bake.Previous);
            bake.Samples.push_back(ProjectIrradiance(cube));
            ++m_CapturedIrradiance;
            if (RenderClockMilliseconds() - start > 12.)
                break;
        }
        return bake.Samples.size() == bake.Grid.Count();
    }

    TextureData IrradianceBake::Finish() const
    {
        const auto count = Grid.Count();
        if (Samples.size() != count)
            throw std::logic_error("Incomplete irradiance bake");
        const int   slabs = Settings.SHOrder == IrradianceOrder::L2 ? 7 : 3;
        TextureData data;
        data.Kind   = TextureKind::Volume3D;
        data.Format = TexturePixelFormat::RGBA16Float;
        data.Usage  = TextureUsage::Data;
        data.Width  = Grid.Size.x;
        data.Height = Grid.Size.y;
        data.Depth  = Grid.Size.z * slabs;
        data.Mips.resize(1);
        auto& pixels = data.Mips[0].Pixels;
        pixels.resize(size_t(count) * 8 * slabs);
        for (uint32_t i = 0; i < count; ++i)
        {
            auto sample = Samples[i];
            bool valid  = sample.BackFaces <= Settings.ValidityThreshold;
            if (!valid)
            {
                // Always read the immutable input. Dilation must not propagate through a wall.
                sample           = {};
                float      total = 0;
                glm::ivec3 cell(i % data.Width, i / data.Width % data.Height, i / (data.Width * data.Height));
                for (int j = 0; j < 27; ++j)
                {
                    glm::ivec3 delta(j % 3 - 1, j / 3 % 3 - 1, j / 9 - 1);
                    auto       p = cell + delta;
                    if (j == 13 || glm::any(glm::lessThan(p, glm::ivec3(0))) ||
                        glm::any(glm::greaterThanEqual(p, Grid.Size)))
                        continue;
                    auto& other = Samples[p.x + Grid.Size.x * (p.y + Grid.Size.y * p.z)];
                    if (other.BackFaces > Settings.ValidityThreshold)
                        continue;
                    float w = 1.f / glm::length(glm::vec3(delta));
                    for (int k = 0; k < 9; ++k)
                        sample.SH[k] += w * other.SH[k];
                    total += w;
                }
                valid = total > 0;
                if (valid)
                    for (auto& c : sample.SH)
                        c /= total;
            }
            if (!valid)
                sample.SH[0].x = -1;
            for (int k = 0; k < 4 * slabs; ++k)
            {
                float value = k == 27 ? float(valid) : sample.SH[k / 3][k % 3];
                auto  half  = glm::packHalf1x16(std::clamp(value, -65504.f, 65504.f));
                std::memcpy(pixels.data() + 8 * (i + count * (k / 4)) + 2 * (k % 4), &half, 2);
            }
        }
        return data;
    }

    struct IrradianceStorage
    {
        struct Slot
        {
            Ref<const TextureAsset> Asset;
            Image3D                 Image;
            uint32_t                Invalid = 0;
        };
        std::weak_ptr<RH::Device> Owner;
        std::map<UUID, Slot>      Slots;
    };
    void Renderer::PrepareIrradianceVolumes(RenderFrame& frame, ViewTarget& target, FrameStatistics::VolumeStats& stats)
    {
        auto& world = frame.World;
        auto& view  = frame.View;
        auto start = RenderClockMilliseconds();
        view.VolumeList.reset();
        view.VolumeTextures = {};
        if (!view.CapturingProbe)
        {
            stats.Captured       = m_CapturedIrradiance;
            m_CapturedIrradiance = 0;
        }
        auto& storage  = world.Irradiance;
        auto  settings = world.Settings.IrradianceVolumes;
        auto  volumes  = settings.Enabled ? world.CollectVolumes() : std::vector<RenderWorld::Volume> {};
        auto& gi = world.DynamicGI;
        const auto config = view.Environment.GlobalIllumination.Validated();
        const bool realtime = !view.CapturingProbe && world.Settings.DynamicGI.Enabled &&
                              config.Method == GlobalIlluminationMethod::RayTraced && RayTracingScene::Available(*m_Device, world);
        // Explicit volume components can be updated independently of the camera.
        // A sprite-only or empty view has no use for the automatic camera grid.
        auto needsGrid = [&] {
            const auto* effects = world.GetVfxWorld();
            if (view.Environment.Fog.Enabled || (effects && !effects->Instances().empty()))
                return true;
            size_t                hits  = 0;
            const ViewShaderDraw* unlit = nullptr;
            for (const auto& item : view.MaterialOrder)
            {
                if (item.Text || item.UI)
                    continue;
                const auto& draw = view.Draws[item.DrawIndex];
                if (unlit && draw.Sprite && draw.Sprite->Unlit && draw.Material == unlit->Material &&
                    draw.ViewMode == unlit->ViewMode)
                    continue;
                const auto assets = frame.GetDrawAssets(view, item.DrawIndex, hits);
                // Standard returns the unlit or plane colour before sampling irradiance.
                if (draw.Sprite && draw.Sprite->Unlit && assets.Bindings && IsStandardShader(assets.Bindings->Shader))
                {
                    unlit = &draw;
                    continue;
                }
                const auto* shader = assets.Shader;
                if (shader && std::any_of(shader->EngineResources.begin(), shader->EngineResources.end(),
                                          [](const auto& resource) {
                                              return resource.Binding == uint32_t(EngineBinding::IrradianceVolumes);
                                          }))
                    return true;
            }
            return false;
        };
        if (realtime && config.CameraVolume && needsGrid())
        {
            for (uint32_t level = 0; level < config.CameraCascades; ++level)
            {
                IrradianceVolumeComponent p;
                p.ProbeSpacing = std::max(.001f, config.CameraVolumeSpacing) * float(1u << level);
                p.Extents = glm::vec3(glm::max(config.CameraVolumeProbes, glm::ivec3(1))) * (.5f * p.ProbeSpacing);
                p.BlendDistance = p.ProbeSpacing;
                auto centre = glm::floor(view.Scene.sceneCamera.Position / p.ProbeSpacing) * p.ProbeSpacing;
                glm::mat4 basis(1);
                basis[3] = glm::vec4(centre, 1);
                volumes.push_back({UUID(0), p, basis});
            }
        }
        world.UpdateCover();
        if (volumes.empty() && !world.Cover)
        {
            storage.reset();
            if (!view.CapturingProbe)
            {
                gi.reset();
                target.GetTemporalState().DynamicGI.reset();
            }
            return;
        }
        using Record = VolumeRecord;
        std::vector<DynamicGIStorage::Grid> grids;
        uint32_t count = 0;
        struct Candidate
        {
            RenderWorld::Volume*    Source;
            IrradianceGrid          Grid;
            float                   Size;
            Ref<const TextureAsset> Previous;
        };
        std::vector<Candidate> visible;
        auto&                  camera = view.Scene.sceneCamera;
        for (auto& v : volumes)
        {
            Ref<const TextureAsset> previous;
            if (view.CapturingIrradiance && v.Id == view.CapturingProbe)
            {
                previous = view.PreviousIrradiance;
                if (!previous)
                    continue;
            }
            else if (!(realtime && v.Settings.Mode == IrradianceVolumeMode::Realtime) &&
                     (!v.Settings.Baked.IsValid() || !world.GetAssetManager()))
                continue;
            IrradianceGrid grid(v.Settings, v.Transform, settings.MaxProbesPerVolume);
            if (!v.Id)
                grid.Size = glm::clamp(config.CameraVolumeProbes, glm::ivec3(1), glm::ivec3(2048));
            auto           m = glm::transpose(camera.camera.GetProjectionMatrix() * camera.viewMatrix * grid.Basis);
            bool           outside = false;
            for (int axis = 0; axis < 3; ++axis)
                for (float sign : {-1.f, 1.f})
                {
                    auto plane = m[3] + sign * m[axis];
                    if (plane.w + glm::dot(glm::abs(glm::vec3(plane)), grid.Extents) < 0)
                        outside = true;
                }
            if (!outside || (realtime && v.Settings.Mode == IrradianceVolumeMode::Realtime))
                visible.push_back({&v, grid, grid.Extents.x * grid.Extents.y * grid.Extents.z, previous});
        }
        std::stable_sort(visible.begin(), visible.end(), [](auto& lhs, auto& rhs) {
            if (!lhs.Source->Id || !rhs.Source->Id) return bool(lhs.Source->Id);
            auto a = lhs.Source->Settings.Importance, b = rhs.Source->Settings.Importance;
            return a == b ? lhs.Size < rhs.Size : a > b;
        });
        if (storage && storage->Owner.lock() != m_Device)
            storage.reset();
        if (storage && !view.CapturingProbe)
            for (auto it = storage->Slots.begin(); it != storage->Slots.end();)
            {
                if (std::none_of(visible.begin(), visible.end(), [&](auto& v) { return v.Source->Id == it->first; }))
                    it = storage->Slots.erase(it);
                else
                    ++it;
            }
        std::vector<Record> records;
        for (auto& v : visible)
        {
            if (v.Source->Id && records.size() >= (std::min)(8u, settings.MaxVisibleVolumes))
                continue;
            auto& p     = v.Source->Settings;
            auto& grid  = v.Grid;
            if (realtime && p.Mode == IrradianceVolumeMode::Realtime)
            {
                grids.push_back({v.Source->Id, grid, int(records.size())});
                records.push_back({grid.Basis, glm::inverse(grid.Basis), {grid.Extents, grid.Spacing},
                                   {p.BlendDistance, p.Intensity, p.NormalBias * grid.Spacing, p.ViewBias * grid.Spacing},
                                   {grid.Size, 0}, {0, p.Importance, int(count), !v.Source->Id}});
                count += grid.Count();
                continue;
            }
            auto  asset = v.Previous;
            if (!asset)
            {
                auto request = world.GetAssetManager()->Request<TextureAsset>(p.Baked);
                if (!request.IsReady())
                    continue;
                asset = request.Asset;
            }
            auto& data  = asset->GetData();
            auto  slabs = p.SHOrder == IrradianceOrder::L2 ? 7 : 3;
            if (data.Kind != TextureKind::Volume3D || data.Format != TexturePixelFormat::RGBA16Float ||
                data.Width != uint32_t(grid.Size.x) || data.Height != uint32_t(grid.Size.y) ||
                data.Depth != uint32_t(grid.Size.z * slabs) || data.Mips.empty())
                continue;
            auto& bytes = data.Mips[0].Pixels;
            if (bytes.size() != size_t(grid.Count()) * 8 * slabs)
                continue;
            if (!storage)
            {
                storage        = std::make_shared<IrradianceStorage>();
                storage->Owner = m_Device;
            }
            auto& slot = storage->Slots[v.Source->Id];
            if (slot.Asset != asset)
            {
                RH::TextureDesc desc;
                desc.Width       = data.Width;
                desc.Height      = data.Height;
                desc.Depth       = data.Depth;
                desc.Dimension   = RH::TextureDimension::Texture3D;
                desc.PixelFormat = RH::Format::RGBA16Float;
                desc.Usage       = RH::TextureUsage::Sampled | RH::TextureUsage::CopyDestination;
                desc.DebugName   = "Baked irradiance";
                slot.Image       = m_Device->CreateTexture(desc);
                auto upload =
                    m_Device->CreateBuffer({bytes.size(), RH::BufferUsage::CopySource, RH::MemoryUsage::Upload});
                upload->Write(0, bytes.data(), bytes.size());
                auto commands = m_Device->CreateCommandList();
                commands->CopyBufferToTexture(upload, 0, slot.Image, {});
                m_Device->Submit(commands);
                slot.Asset   = asset;
                slot.Invalid = 0;
                for (uint32_t i = 0; i < grid.Count(); ++i)
                {
                    uint16_t     marker;
                    const size_t offset = slabs == 7 ? 8 * (i + 6 * grid.Count()) + 6 : 8 * i;
                    std::memcpy(&marker, bytes.data() + offset, 2);
                    const float value = glm::unpackHalf1x16(marker);
                    if (slabs == 7 ? value <= 0 : value < 0)
                        ++slot.Invalid;
                }
            }
            stats.Invalid += slot.Invalid;
            stats.TextureBytes += bytes.size();
            view.VolumeTextures[records.size()] = slot.Image;
            records.push_back({grid.Basis,
                               glm::inverse(grid.Basis),
                               {grid.Extents, grid.Spacing},
                               {p.BlendDistance, p.Intensity, p.NormalBias * grid.Spacing, p.ViewBias * grid.Spacing},
                               {grid.Size, int(p.SHOrder)},
                               {int(records.size()), p.Importance, 0, 0}});
        }
        auto cover = world.Cover;
        size_t coverBytes = cover ? cover->Packed.size()*sizeof(float) : 0;
        stats.Visible = uint32_t(records.size());
        if (!count && !view.CapturingProbe)
        {
            gi.reset();
            target.GetTemporalState().DynamicGI.reset();
        }
        if (count)
        {
            auto shared = gi && gi->Owner.lock() == m_Device ? gi->Shared :
                          std::make_shared<DynamicGIStorage::Components>();
            auto& history = target.GetTemporalState().DynamicGI;
            if (!history || history->Shared != shared)
            {
                history = std::make_shared<DynamicGIStorage>();
                history->Owner = m_Device;
                history->Shared = shared;
            }
            gi = history;
            auto& s = *gi;
            const auto* app = Application::TryGet();
            s.WorldFrame = view.RenderTextureFrame.value_or(app ? app->GetFrameNumber() : target.GetFrameNumber());
            const auto components = size_t(std::count_if(grids.begin(), grids.end(), [](const auto& g) { return bool(g.Id); }));
            // A sky edit invalidates accumulated radiance, including probes outside this frame's budget.
            // Skybox visibility and background exposure do not affect traced rays.
            const DynamicGIStorage::SkyLighting sky {
                view.EnvironmentMaps.RadianceMap, view.Environment.DiffuseIntensity, view.Environment.Rotation};
            if ((components && shared->Sky.RequiresReset(sky)) || components != shared->Grids.size() ||
                !std::equal(grids.begin(), grids.begin() + components, shared->Grids.begin(),
                    [](const auto& a, const auto& b) {
                        return a.Id == b.Id && a.Lattice.Size == b.Lattice.Size &&
                               a.Lattice.Basis == b.Lattice.Basis && a.Lattice.Spacing == b.Lattice.Spacing;
                    }))
            {
                *shared = {};
                shared->Grids.assign(grids.begin(), grids.begin() + components);
                for (auto& grid : shared->Grids)
                    shared->Count += grid.Lattice.Count();
                shared->Inactive.resize(shared->Count);
            }
            const auto atlasBytes = uint64_t(count) * (s.MomentBytes + s.LightBytes * (sky.Radiance ? 2 : 1));
            s.Reset = !s.Atlas || grids.size() != s.Grids.size() || s.CoverBytes != coverBytes ||
                      s.AtlasBytes != atlasBytes;
            shared->Sky = sky;
            const bool skyChanged = s.Sky.RequiresReset(sky);
            s.AdaptingSky = !skyChanged && s.Sky != sky;
            if (skyChanged)
                s.Frame = 0;
            s.Sky = sky;
            s.Scroll = {};
            for (size_t i = 0; !s.Reset && i < grids.size(); ++i)
            {
                auto& a = grids[i].Lattice;
                auto& b = s.Grids[i].Lattice;
                s.Reset = grids[i].Id != s.Grids[i].Id || a.Size != b.Size || a.Spacing != b.Spacing ||
                          (grids[i].Id && a.Basis != b.Basis);
                if (!grids[i].Id)
                    s.Scroll = grids[i].Scroll = glm::ivec3(glm::round(glm::vec3(a.Basis[3]-b.Basis[3])/a.Spacing));
            }
            if (s.Reset)
            {
                s.CoverBytes = coverBytes;
                s.UploadedCover.reset();
                s.AtlasBytes = atlasBytes;
                s.Atlas = m_Device->CreateBuffer({sizeof(s.Data) + count*sizeof(glm::vec4) + s.AtlasBytes + coverBytes,
                    RH::BufferUsage::Storage | RH::BufferUsage::CopyDestination | RH::BufferUsage::CopySource,
                    RH::MemoryUsage::DeviceLocal});
            }
            // Lighting changes clear probe validity in place without reallocating the atlas.
            s.Reset = s.Reset || skyChanged;
            if (s.Reset)
            {
                s.Inactive.assign(count, 0);
                s.DebugAtlas.clear();
                s.Readbacks.clear();
                s.Cursor = 0;
                std::fill_n(s.CascadeCursor, 4, 0u);
            }
            s.Grids = std::move(grids);
            s.Data.Counts = {int(records.size()), int(count), 0,
                             view.EnvironmentMaps.RadianceMap ? glm::floatBitsToInt(view.Environment.Reflections.Validated().MaxRoughness) : -1};
            std::copy(records.begin(), records.end(), s.Data.Volumes);
            view.VolumeList = s.Atlas;
        }
        else if (!records.empty() || cover)
        {
            glm::ivec4 header(int(records.size()), 0, cover ? 2*cover->Size : 0, 0);
            view.VolumeList = m_Device->CreateBuffer(
                {sizeof(DynamicGIStorage::Header)+coverBytes, RH::BufferUsage::Storage, RH::MemoryUsage::Upload});
            view.VolumeList->Write(0, &header, sizeof(header));
            if (!records.empty()) view.VolumeList->Write(sizeof(header), records.data(), records.size() * sizeof(Record));
            if (cover) view.VolumeList->Write(sizeof(DynamicGIStorage::Header),cover->Packed.data(),coverBytes);
        }
        stats.CpuMilliseconds = RenderClockMilliseconds() - start;
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::Irradiance {1, [](unsigned) -> Shaders::Source {
                                                   return {"Irradiance volume SH projection",
                                                           {},
                                                           {},
                                                           R"glsl(#version 450
layout(local_size_x=64) in;
layout(set=0,binding=0) uniform samplerCube sourceCube;
layout(std430,set=0,binding=1) writeonly buffer Output { vec4 result[10]; };
shared vec4 sums[640];
void main(){
    int lane=int(gl_LocalInvocationIndex);
    int side=textureSize(sourceCube,0).x;
    vec3 sh[9];
    for(int k=0;k<9;++k) sh[k]=vec3(0);
    float total=0., backs=0.;
    for(int i=lane;i<6*side*side;i+=64){
        vec2 uv=(vec2(i%side,i/side%side)+.5)*2./float(side)-1.;
        vec3 dirs[6]=vec3[](vec3(1,-uv.y,-uv.x),vec3(-1,-uv.y,uv.x),
            vec3(uv.x,1,uv.y),vec3(uv.x,-1,-uv.y),vec3(uv.x,-uv.y,1),vec3(-uv.x,-uv.y,-1));
        vec3 d=normalize(dirs[i/(side*side)]);
        float x=d.x,y=d.y,z=d.z;
        float w=pow(1.+dot(uv,uv),-1.5);
        vec4 c=textureLod(sourceCube,d,0.);
        total+=w;
        if(c.a<0.) backs+=1.;
        float h[9]=float[](.282094792,.488602512*y,.488602512*z,.488602512*x,
            1.09254843*x*y,1.09254843*y*z,.315391565*(3.*z*z-1.),1.09254843*x*z,.546274215*(x*x-y*y));
        for(int k=0;k<9;++k) sh[k]+=c.rgb*(w*h[k]);
    }
    for(int k=0;k<9;++k) sums[64*k+lane]=vec4(sh[k],0.);
    sums[576+lane]=vec4(total,backs,0,0);
    for(int stepSize=32;stepSize>0;stepSize/=2){
        barrier();
        if(lane<stepSize) for(int k=0;k<10;++k)
            sums[64*k+lane]+=sums[64*k+lane+stepSize];
    }
    barrier();
    if(lane<9) result[lane]=sums[64*lane]*(12.566370614/sums[576].x);
    if(lane==9) result[9]=vec4(sums[576].y/float(6*side*side));
}
)glsl"};
                                               }};
#endif

} // namespace Kans

#include "DynamicGI.inl"
