#pragma once
#include <memory>
#include <vector>
#include "KansEditorCore/Profiling/BenchmarkReport.h"

namespace Kans
{
    class Project;
    struct PassStatistics;
    class Scene;
    class AssetManager;
    namespace RenderHardware
    {
        class Device;
    }
} // namespace Kans

namespace Kans::Benchmark
{
    std::string PassCapacityError(const std::vector<PassStatistics>& passes, size_t limit);
    YAML::Node RunComplex(const Options& options, const std::shared_ptr<RenderHardware::Device>& device);
    YAML::Node RunScene(Scene&                                         scene,
                        AssetManager&                                  assets,
                        const Options&                                 options,
                        const std::shared_ptr<RenderHardware::Device>& device);
    YAML::Node RunProjectScene(Project&                                       project,
                               const std::filesystem::path&                   sceneFile,
                               const Options&                                 options,
                               const std::shared_ptr<RenderHardware::Device>& device);

    // Writes the report even when comparison flags a regression. IO/schema failures throw.
    int Finish(const Options& options, YAML::Node report);
} // namespace Kans::Benchmark
