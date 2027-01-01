#include "kspch.h"
#include "RuntimeState.h"
#include <optional>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/RHI/LoadCounters.h"
#include "Kans3D/Asset/Runtime/ShaderCompileCounter.h"
#include "Kans3D/Asset/Importer/Build/ImportWorkers.h"
#include "Kans3D/Core/WorkCancellation.h"
#include "Kans3D/Core/WindowStartup.h"
#include "Kans3D/Audio/Mixer/OfflineBusCapture.h"
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Kans3D/Core/Debug/Profiler.h"
#include "Kans3D/Audio/Profiling/AudioProfileCapture.h"
#include "Kans3D/Asset/Runtime/ShaderInspectionCache.h"
#include "Kans3D/Core/Base/TypeIndex.h"
#include <spdlog/details/registry.h>
#include <unordered_map>

namespace Kans
{
    std::string           KansFileSystem::s_ProjectName;
    OffscreenSession*     OffscreenSession::Current = nullptr;
    std::atomic<uint64_t> RenderHardware::LoadCounters::Queued {}, RenderHardware::LoadCounters::Finished {},
        RenderHardware::LoadCounters::Uploaded {};
    std::atomic<uint64_t> ShaderCompilerCalls {0};

    namespace
    {
        std::optional<RuntimeWorkers>& Workers()
        {
            static std::optional<RuntimeWorkers> workers(std::in_place);
            return workers;
        }
    } // namespace

    // Construct storage before registering the executable guard's destructor.
    // On ELF a function-local static first used in main would otherwise die first.
    RuntimeWorkerLifetime::RuntimeWorkerLifetime() { (void)Workers(); }
    RuntimeWorkerLifetime::~RuntimeWorkerLifetime() { Workers().reset(); }

    RuntimeWorkers& SharedWorkers() { return *Workers(); }

    std::unique_ptr<ParallelFor>& RecordingWorkers()
    {
        auto&           workers = SharedWorkers();
        std::lock_guard lock(workers.RecordingMutex);
        return workers.Recording[std::this_thread::get_id()];
    }

    void RunImportJobs(size_t count, void* context, void (*job)(void*, size_t))
    {
        if (count < 2)
        {
            if (count)
                job(context, 0);
            return;
        }
        auto&            workers = SharedWorkers();
        std::unique_lock lock(workers.Dispatch, std::try_to_lock);
        if (lock)
        {
            if (!workers.Imports)
                workers.Imports = std::make_unique<ParallelFor>(ImportWorkerCount);
            workers.Imports->Run(count, context, job);
        }
        else
            for (size_t i = 0; i < count; ++i)
                job(context, i);
    }

    OfflineBusCapture*& OfflineBusCapture::Active()
    {
        static thread_local OfflineBusCapture* value = nullptr;
        return value;
    }

    Window*& StartupEvents::Active()
    {
        static thread_local Window* value {};
        return value;
    }

#ifndef KS_DIST
    uint32_t& ProfileFixedSteps()
    {
        static thread_local uint32_t value {};
        return value;
    }

    uint64_t& ProfileShaderCompiles()
    {
        static thread_local uint64_t value {};
        return value;
    }

    ProfileCompileNames*& ProfileCompileCapture()
    {
        static thread_local ProfileCompileNames* value {};
        return value;
    }

    std::vector<std::string>*& ProfileWorkerPipelineCompiles()
    {
        static thread_local std::vector<std::string>* value {};
        return value;
    }
#endif

#if defined(TRACY_ENABLE) && defined(KANS_TRACY_MEMORY)
    bool& ProfilerMemoryPaused()
    {
        static thread_local bool value {};
        return value;
    }
#endif

    AudioProfileMix*& AudioProfileActiveMix()
    {
        static thread_local AudioProfileMix* value {};
        return value;
    }

    ShaderInspectionCache& ShaderInspections()
    {
        static thread_local ShaderInspectionCache value {};
        return value;
    }

    uint32_t ComponentTypeIndex(std::string_view name)
    {
        static std::mutex                                mutex;
        static std::unordered_map<std::string, uint32_t> indices;
        std::lock_guard                                  lock(mutex);
        return indices.try_emplace(std::string(name), uint32_t(indices.size())).first->second;
    }
} // namespace Kans

namespace spdlog::details
{
    registry& registry::instance()
    {
        static registry instance;
        return instance;
    }
} // namespace spdlog::details
