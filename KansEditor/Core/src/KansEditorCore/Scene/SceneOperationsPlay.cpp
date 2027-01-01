#include "SceneOperations.h"
#include <chrono>
#include <exception>
#include <map>
#include <stdexcept>
#include <system_error>
#include <utility>
#include "Kans3D/Renderer/View/Sorting.h"
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <fstream>
#include <future>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Audio/AudioEngine.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Scene/Runtime/ScriptedInput.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/UI/UIAsset.h"
#include "Kans3D/UI/UIInstance.h"
#include "KansEditorCore/Audio/OfflineLevels.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "EntityCreation.h"
#include "SceneFieldTypes.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#endif
#include "SceneCommandExecution.h"

namespace Kans
{
    using namespace SceneCommand;

    J SceneOperations::Stats(const ScenePlaySession& play, const J& args)
    {
        Check("frame_stats", args, OperationAccess::Read);
        float period = args.value("seconds", 1.f);
        Require(period > 0 && period <= 30, "Choose a period above 0 and up to 30 seconds");
        Require(!play.Samples().empty(), "No Play frames. Call play_start first");
        struct Metric
        {
            double Sum = 0, Worst = 0;
            unsigned Count = 0;
            void Add(double value)
            {
                ++Count;
                Sum += value;
                if (value > Worst)
                    Worst = value;
            }
            J Report() const
            {
                if (!Count)
                    return nullptr;
                return {{"average", Sum / Count}, {"worst", Worst}, {"samples", Count}};
            }
        };
        Metric cpu, gpu, draws, memory;
        std::map<std::string, double> passes;
        for (const auto& frame : play.Samples())
        {
            if (frame.Time <= play.GetPlayTime() - period)
                continue;
            cpu.Add(frame.UpdateMs);
            if (frame.GpuMs)
                gpu.Add(*frame.GpuMs);
            if (frame.Draws)
                draws.Add(double(*frame.Draws));
            if (frame.DeviceBytes)
                memory.Add(double(*frame.DeviceBytes));
            for (const auto& pass : frame.Passes)
                if (pass.second > passes[pass.first])
                    passes[pass.first] = pass.second;
        }
        std::vector<std::pair<double, std::string>> ranked;
        for (const auto& pair : passes)
            ranked.emplace_back(pair.second, pair.first);
        std::sort(ranked.rbegin(), ranked.rend());
        if (ranked.size() > 5)
            ranked.resize(5);
        return {{"updateCpuMs", cpu.Report()}, {"gpuMs", gpu.Report()}, {"drawCalls", draws.Report()},
                {"deviceBytes", memory.Report()}, {"worstPassMs", ranked}};
    }

    J SceneOperations::LogRead(const J& args)
    {
        Check("log_read", args, OperationAccess::Read);
        const auto limit = args.value("limit", 50u);
        Require(limit >= 1 && limit <= 200, "limit must be 1 to 200");
        auto position = args.value("since", uint64_t(0));
        auto level = args.value("level", ""), source = args.value("source", ""), text = args.value("text", "");
        auto entries = Log::Since(position);
        bool dropped = !entries.empty() && entries.front().Position > position + 1;
        J rows = J::array();
        size_t bytes = 0;
        for (const auto& item : entries)
        {
            if ((!level.empty() && level != item.LevelName) || (!source.empty() && source != item.Source) ||
                item.Text.find(text) == std::string::npos)
            {
                position = item.Position;
                continue;
            }
            if (!rows.empty() && rows.back()["text"] == item.Text && rows.back()["level"] == item.LevelName &&
                rows.back()["source"] == item.Source)
                rows.back()["count"] = rows.back()["count"].get<unsigned>() + 1;
            else
            {
                if (rows.size() >= limit || bytes >= 65536)
                    break;
                bytes += item.Text.size();
                J row = {{"level", item.LevelName}, {"source", item.Source}, {"text", item.Text}, {"count", 1}};
                auto suffix = item.Text.find(".cs:line ");
                if (suffix != std::string::npos)
                {
                    auto start = item.Text.rfind(" in ", suffix);
                    if (start != std::string::npos)
                        row["file"] = item.Text.substr(start + 4, suffix - start - 1);
                    int line = 0;
                    auto first = item.Text.data() + suffix + 9;
                    if (std::from_chars(first, item.Text.data() + item.Text.size(), line).ec == std::errc {})
                        row["line"] = line;
                }
                rows.push_back(std::move(row));
            }
            position = item.Position;
        }
        return {{"entries", std::move(rows)}, {"position", position}, {"dropped", dropped}};
    }

    J SceneOperations::WithLog(J result, uint64_t& position)
    {
        unsigned errors = 0, warnings = 0;
        result["since"] = position;
        for (const auto& item : Log::Since(position))
        {
            const bool exception = item.Text.rfind("Script exception entity=", 0) == 0;
            errors += exception || item.LevelName == "error" || item.LevelName == "critical";
            if (exception && (result.contains("active") || result.contains("updateError")) &&
                result.value("updateError", "") == "")
                result["updateError"] = item.Text;
            warnings += item.LevelName == "warning";
            position = item.Position;
        }
        if (errors || !result.contains("active"))
            result["newErrors"] = errors;
        if (warnings || !result.contains("active"))
            result["newWarnings"] = warnings;
        return result;
    }

    J SceneOperations::BuildReport(const ScriptBuild::Result& build, bool loaded, const std::string& error, Scene* scene)
    {
        J rows = J::array();
        unsigned warnings = 0;
        for (const auto& d : build.Diagnostics)
        {
            warnings += d.Severity == "warning";
            if (auto logger = Log::GetCoreLogger())
                logger->log(d.Severity == "warning" ? spdlog::level::warn : spdlog::level::err,
                            "{}:{}:{} {} {}", d.File.generic_u8string(), d.Line, d.Column, d.Code, d.Message);
            rows.push_back({{"file", d.File.generic_u8string()}, {"line", d.Line}, {"column", d.Column},
                            {"level", d.Severity}, {"code", d.Code}, {"message", d.Message}});
        }
        J result = {{"compiled", build.Success}, {"reloaded", loaded}, {"diagnostics", std::move(rows)},
                    {"warnings", warnings}, {"errors", build.ErrorCount}, {"lostFields", J::array()}};
        if (loaded && scene)
        {
            auto visit = [&](auto&& self, Entity entity) -> void {
                if (entity.HasComponent<ScriptComponent>())
                    for (const auto& entry : entity.GetComponent<ScriptComponent>().Entries)
                    {
                        if (entry.Fields.empty())
                            continue;
                        auto stored = J(entry.Fields).dump();
                        auto fields = J::parse(ScriptEngine::Fields(0, entry.InstanceID, entry.ClassName, stored.c_str()),
                                               nullptr, false);
                        for (const auto& pair : entry.Fields)
                        {
                            bool restored = false;
                            if (fields.is_array())
                                for (const auto& field : fields)
                                {
                                    auto& aliases = field.at("aliases");
                                    if (field.at("name") == pair.first ||
                                        std::find(aliases.begin(), aliases.end(), pair.first) != aliases.end())
                                        restored = field.value("restored", true);
                                }
                            if (!restored)
                                result["lostFields"].push_back({{"entity", Id(entity)}, {"class", entry.ClassName},
                                                               {"field", pair.first}});
                        }
                    }
                for (auto child : scene->GetChildren(entity))
                    self(self, child);
            };
            for (auto entity : scene->GetRootEntities())
                visit(visit, entity);
        }
        if (!error.empty())
            result["reason"] = error;
        else if (!build.Success && build.Diagnostics.empty())
            result["reason"] = build.Output.substr(0, 2048);
        return result;
    }

    J SceneOperations::PlayState(const ScenePlaySession& play, const std::string& scene)
    {
        J ui = {{"device", "KeyboardMouse"}, {"focus", nullptr}, {"stack", J::array()}, {"modal", false}};
        if (auto current = play.ActiveScene())
        {
            const auto& context = current->UI();
            if (context.Device() == UIInputDevice::Gamepad)
                ui["device"] = "Gamepad";
            ui["modal"] = context.Modal();
            for (auto& entry : context.Stack())
                ui["stack"].push_back(std::to_string(uint64_t(entry.ID)));
            if (auto& focus = context.Focus(); focus)
                ui["focus"] = {
                    {"entity", std::to_string(uint64_t(focus.Entity))}, {"screen", focus.Screen}, {"path", focus.Path}};
        }
        J result = {{"active", play.IsActive()},
                    {"paused", play.GetState() == ScenePlaySession::State::Paused},
                    {"time", play.GetPlayTime()},
                    {"frame", play.GetFrameCount()},
                    {"scene", play.GetLoadedScene().empty() ? scene : play.GetLoadedScene()}};
        if (!ui["stack"].empty() || !ui["focus"].is_null() || ui["device"] == "Gamepad")
            result["ui"] = std::move(ui);
        if (!play.GetLastUpdateError().empty())
            result["updateError"] = play.GetLastUpdateError();
        if (!play.GetLastLoadError().empty())
            result["loadError"] = play.GetLastLoadError();
        return result;
    }

    J SceneOperations::UIStack(ScenePlaySession& play, const J& args)
    {
        Check("ui_stack", args, OperationAccess::Run);
        Require(play.IsActive(), "Play stopped. Call play_start first");
        auto& scene = *play.ActiveScene();
        scene.SyncScreens();
        const auto action = args.at("action").get<std::string>();
        if (action == "push")
        {
            auto     id     = args.value("entity", std::string());
            uint64_t number = 0;
            auto     parsed = std::from_chars(id.data(), id.data() + id.size(), number);
            Require(parsed.ec == std::errc {} && parsed.ptr == id.data() + id.size() && number &&
                        scene.PushScreen(UUID(number)),
                    "Choose the UUID of an active Screen or Modal");
        }
        else
            Require(action == "pop" && scene.PopScreen(), "No screen to pop");
        scene.FlushScreens();
        auto top = uint64_t(scene.UI().TopScreen());
        return {{"accepted", true}, {"top", top ? J(std::to_string(top)) : J(nullptr)}};
    }

    J SceneOperations::Input(ScenePlaySession& play, const J& args, std::shared_ptr<void> owner)
    {
        Check("input", args, OperationAccess::Run);
        Require(play.IsActive(), "Play stopped. Call play_start first");
        const auto& events = args.at("events");
        QueueScriptedInput(play, events, std::move(owner), Suggest);
        return {{"queued", events.size()}, {"time", play.GetPlayTime()}};
    }

    J SceneOperations::Observe(ScenePlaySession& play, Scene& scene, const std::string& initial,
                               const std::string& op, const J& args, J* pending)
    {
        Check(op, args, OperationAccess::Run);
        Require(play.IsActive(), "Play stopped. Call play_start first");
        const bool watch = op == "watch";
        if (pending && !pending->contains("start"))
            (*pending)["start"] = play.GetPlayTime();
        const float start = pending ? pending->at("start").get<float>() : play.GetPlayTime();
        const float seconds = args.value("seconds", 0.f);
        const float limit = watch ? seconds : args.value("timeout", seconds > 5.f ? seconds : 5.f);
        const float interval = args.value("interval", 0.1f);
        Require(limit >= 0 && limit <= 30 && seconds >= 0 && interval > 0, "Use 0 to 30 seconds and a positive interval");
        auto read = [&](const J& field) {
            J query = {{"path", field.at("path")}};
            if (field.contains("entity"))
                query["entity"] = field.at("entity");
            return Execute(scene, "read", query).at("value");
        };
        J rows = pending && pending->contains("rows") ? std::move(pending->at("rows")) : J::array();
        J value;
        if (watch)
            Require(!args.at("values").empty() && args.at("values").size() <= 16 && seconds / interval <= 255,
                    "Watch 1 to 16 values for at most 256 samples");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        bool resume = play.GetState() == ScenePlaySession::State::Playing;
        auto run = [&]() -> J {
            for (int step = 0; ; ++step)
            {
                float time = play.GetPlayTime(), elapsed = time - start;
                bool done = elapsed + 0.00001f >= limit || step >= 3600 || std::chrono::steady_clock::now() >= deadline;
                if (watch)
                {
                    if (elapsed + 0.00001f >= float(rows.size()) * interval)
                    {
                        J row = J::array({time});
                        for (const auto& field : args.at("values"))
                            row.push_back(read(field));
                        rows.push_back(std::move(row));
                    }
                    if (done)
                        return {{"rows", std::move(rows)}, {"time", time}, {"timeout", elapsed + 0.00001f < limit}};
                }
                else
                {
                    bool match;
                    if (args.contains("path"))
                    {
                        value = read(args);
                        const auto& target = args.at("value");
                        auto cmp = args.value("compare", "==");
                        Require(cmp == "==" || cmp == "!=" || cmp == ">" || cmp == "<" || cmp == ">=" || cmp == "<=",
                                "Use ==, !=, >, <, >= or <=");
                        match = cmp == "==" ? value == target : cmp == "!=" ? value != target :
                                cmp == ">" ? value > target : cmp == "<" ? value < target :
                                cmp == ">=" ? value >= target : value <= target;
                    }
                    else if (args.contains("exists"))
                    {
                        try { value = bool(Execute(scene, "read", {{"entity", args.at("entity")}, {"path", "TagComponent.Tag"}}).contains("value")); }
                        catch (const std::invalid_argument& e)
                        {
                            if (std::string(e.what()).rfind("Unknown entity ", 0) != 0)
                                throw;
                            value = false;
                        }
                        match = value == args.at("exists");
                    }
                    else if (args.contains("log"))
                    {
                        auto rows = LogRead({{"since", args.value("since", uint64_t(0))}, {"text", args.at("log")}, {"limit", 1}});
                        match = !rows.at("entries").empty();
                        value = match ? rows.at("entries").at(0).at("text") : J(nullptr);
                    }
                    else if (args.contains("scene"))
                    {
                        value = play.GetLoadedScene().empty() ? initial : play.GetLoadedScene();
                        match = value == args.at("scene");
                    }
                    else
                    {
                        Require(args.contains("seconds"), "Specify seconds, scene, exists or path and value");
                        value = elapsed;
                        match = elapsed + 0.00001f >= seconds;
                    }
                    if (done || match)
                        return {{"time", time}, {"value", value}, {"timeout", !match}};
                }
                if (pending)
                {
                    if (!resume)
                        Advance(play, scene, 1);
                    (*pending)["rows"] = std::move(rows);
                    return J(J::value_t::discarded);
                }
                Advance(play, scene, 1);
            }
        };
        try
        {
            auto result = run();
            if (resume && play.IsActive())
                play.Play(scene);
            return result;
        }
        catch (...)
        {
            if (resume && play.IsActive())
                play.Play(scene);
            throw;
        }
    }
} // namespace Kans

namespace Kans::SceneCommand
{
    void MixStep(ScenePlaySession&   play,
                        Scene&              scene,
                        double              previous = 0,
                        std::vector<float>* output   = nullptr,
                        OfflineLevels*      levels   = nullptr)
    {
        auto* audio = scene.GetAudioEngine();
        if (!audio || audio->GetMode() != AudioOutputMode::Offline || !play.GetFrameCount())
            return;
        // Round absolute boundaries once, including across successive exports and rate changes.
        auto       boundary = [&](double seconds) { return uint64_t(std::llround(seconds * audio->GetSampleRate())); };
        const auto count    = boundary(play.GetElapsedSeconds()) - boundary(previous);
        if (!count)
            return;
        std::vector<float> scratch;
        auto&              data   = output ? *output : scratch;
        auto               offset = data.size();
        data.resize(offset + count * audio->GetOutputFormat().Channels);
        const auto written =
            levels ? levels->Render(*audio, data.data() + offset, count) : audio->Render(data.data() + offset, count);
        Require(written == count, "Offline audio stopped before the frame ended");
    }
} // namespace Kans::SceneCommand

namespace Kans
{
    static void StepFrames(ScenePlaySession&   play,
                           Scene&              scene,
                           int                 frames,
                           std::vector<float>* output,
                           OfflineLevels*      levels = nullptr)
    {
        Require(frames >= 1 && frames <= 600, "frames must be 1 to 600");
        Require(play.IsActive(), "Play stopped. Call play_start first");
        play.Pause();
        // Events check bus pause at trigger time, during the scene step, before Render pulls samples.
        struct RestorePause
        {
            AudioEngine* Engine;
            ScenePlaySession& Play;
            ~RestorePause()
            {
                if (Engine && Play.GetState() == ScenePlaySession::State::Paused)
                    Engine->SetGamePaused(true);
            }
        } restore {scene.GetAudioEngine(), play};
        if (restore.Engine && restore.Engine->GetMode() == AudioOutputMode::Offline)
            restore.Engine->SetGamePaused(false);
        else
            restore.Engine = nullptr;
        for (int i = 0; i < frames; ++i)
        {
            const double previous = play.GetElapsedSeconds();
            play.Step();
            play.Update(scene, ScenePlaySession::FixedStep);
            Require(play.IsActive(), "Play stopped. " + play.GetLastUpdateError());
            MixStep(play, scene, previous, output, levels);
        }
    }
    void SceneOperations::Advance(ScenePlaySession& play, Scene& scene, int frames)
    {
        StepFrames(play, scene, frames, nullptr);
    }
} // namespace Kans

namespace Kans::SceneCommand
{
    J MixRange(ScenePlaySession& play, Scene& scene, const fs::path& root, const J& args)
    {
        auto file  = fs::weakly_canonical(root / fs::u8path(args.at("out").get<std::string>()));
        auto local = file.lexically_relative(root);
        Require(!local.empty() && *local.begin() != ".." && file.extension() == ".wav" && !fs::exists(file),
                "Choose a new .wav file inside the project");
        auto* audio = scene.GetAudioEngine();
        Require(audio && audio->GetMode() == AudioOutputMode::Offline, "Start headless Play before mixing");
        const auto     start    = play.GetFrameCount();
        const uint32_t channels = audio->GetOutputFormat().Channels, rate = audio->GetSampleRate();
        struct StagedWave
        {
            fs::path File;
            ~StagedWave()
            {
                std::error_code ignored;
                if (!File.empty())
                    fs::remove(File, ignored);
            }
        } staged {file.parent_path() / ("mix-" + std::to_string(uint64_t(UUID {})) + ".tmp")};
        std::ofstream stream(staged.File, std::ios::binary);
        Require(stream.is_open(), "Cannot open offline audio output " + file.generic_u8string());
        std::vector<float> samples;
        OfflineLevels      levels(*audio);
        play.RunOfflineExport([&] {
            StepFrames(play, scene, args.at("frames").get<int>(), &samples, &levels);
            const uint32_t bytes = uint32_t(samples.size() * sizeof(float));
            auto           word  = [&](uint32_t value, int size = 4) {
                for (int i = 0; i < size; ++i)
                    stream.put(char((value >> (8 * i)) & 255));
            };
            stream.write("RIFF", 4);
            word(36 + bytes);
            stream.write("WAVEfmt ", 8);
            word(16);
            word(3, 2); // IEEE float
            word(channels, 2);
            word(rate);
            word(rate * channels * 4);
            word(channels * 4, 2);
            word(32, 2);
            stream.write("data", 4);
            word(bytes);
            stream.write(reinterpret_cast<const char*>(samples.data()), bytes);
            stream.close();
            Require(stream.good(), "Cannot write offline audio to " + file.generic_u8string());
            // Atomically expose the completed file, never replacing a concurrent export.
            std::error_code error;
#ifdef _WIN32
            if (!MoveFileExW(staged.File.c_str(), file.c_str(), 0))
                error = std::error_code(GetLastError(), std::system_category());
#elif defined(__APPLE__)
            if (renamex_np(staged.File.c_str(), file.c_str(), RENAME_EXCL) != 0)
                error = std::error_code(errno, std::generic_category());
#else
            if (renameat2(AT_FDCWD, staged.File.c_str(), AT_FDCWD, file.c_str(), RENAME_NOREPLACE) != 0)
                error = std::error_code(errno, std::generic_category());
#endif
            Require(!error, "Cannot publish offline audio to " + file.generic_u8string() + ": " + error.message());
            staged.File.clear();
        });
        J meters = J::object(), voices = J::array();
        for (const auto& bus : audio->GetBuses())
            if (auto meter = audio->GetBusMeter(bus.Name))
                for (const auto& channel : meter->Channels)
                    meters[bus.Name].push_back({{"peak", channel.Peak}, {"rms", channel.Rms}});
        std::vector<AudioVoiceInfo> snapshot;
        audio->GetVoiceSnapshot(snapshot);
        for (const auto& voice : snapshot)
            voices.push_back({{"occlusion", voice.Acoustics.Occlusion}, {"state", int(voice.State)}});
        return {{"path", file.generic_u8string()},
                {"startFrame", start},
                {"endFrame", play.GetFrameCount()},
                {"sampleRate", rate},
                {"samples", samples.size() / channels},
                {"levels", levels.Report()},
                {"buses", meters},
                {"voices", voices}};
    }
} // namespace Kans::SceneCommand

namespace Kans
{

    Ref<Scene> SceneOperations::RunningScene() const
    {
        return Play.IsActive() ? Documents.at(Selected).Current : Ref<Scene>{};
    }

    Ref<Scene> SceneOperations::Preview() const
    {
        Require(Documents.count(Selected) != 0, "Open a scene first");
        auto result = CreateRef<Scene>();
        result->Restore(Documents.at(Selected).Current->Capture());
        return result;
    }

    J SceneOperations::RunTests(Scene& source, const fs::path& root, const fs::path& file, const J& args)
    {
        auto step = BeginTests(source, root, file, args);
        J    result;
        while (!step(result))
        {
        }
        return result;
    }

    SceneOperations::TestStep SceneOperations::BeginTests(Scene& source, fs::path root, fs::path file, J args)
    {
        Check("test_run", args, OperationAccess::Run);
        using Clock  = std::chrono::steady_clock;
        auto command = [](const std::string& key) {
            auto reply = ScriptEngine::ProjectCommand(key);
            Require(!reply.empty(), "Build project scripts with test support first");
            return J::parse(reply);
        };
        auto limit = args.value("limit", 600);
        Require(limit > 0 && limit <= 3600, "Choose 1 to 3600 frames");
        auto filter  = args.value("filter", "");
        auto catalog = command("list");
        Require(catalog.contains("tests"), catalog.value("message", "Cannot list tests"));
        struct Run
        {
            Ref<Scene>           scene;
            ScenePlaySession     session;
            std::shared_ptr<int> owner    = std::make_shared<int>(0);
            J                    rows     = J::array(), row;
            size_t               index    = 0;
            int                  failures = 0, frame = 0;
            Clock::time_point    start;
            ~Run()
            {
                if (scene)
                {
                    if (session.IsActive())
                        session.Stop(*scene);
                    ScriptEngine::ProjectCommand("clear");
                }
            }
        };
        auto state = std::make_shared<Run>();
        return [=, &source](J& result) mutable {
            auto& [scene, session, owner, rows, row, index, failures, frame, start] = *state;
            auto& tests                                                             = catalog.at("tests");
            while (index < tests.size())
            {
                auto& entry = tests[index];
                auto  label = entry.at("name").get<std::string>();
                if (args.value("exact", false) ? label != filter : label.find(filter) == std::string::npos)
                {
                    ++index;
                    continue;
                }
                if (!scene && (rows.size() >= 64 || rows.dump().size() > 65536))
                    break;
                if (args.value("list", false))
                {
                    rows.push_back(entry);
                    ++index;
                    continue;
                }
                result = {{"name", label}, {"frame", frame}, {"completed", rows.size()}};
                try
                {
                    if (!scene)
                    {
                        start        = Clock::now();
                        scene        = CreateRef<Scene>();
                        row          = nullptr;
                        auto initial = file;
                        if (entry.at("scene") == "")
                            scene->Restore(source.Capture());
                        else
                        {
                            initial       = fs::canonical(root / fs::u8path(entry.at("scene").get<std::string>()));
                            auto relative = initial.lexically_relative(fs::canonical(root));
                            Require(!relative.empty() && *relative.begin() != ".." && initial.extension() == ".kans",
                                    "Choose a project scene");
                            scene = Checked(SceneSerializer::DeserializeChecked(initial));
                        }
                        scene->SetPrefabAssetManager(source.GetAssetManager());
                        session.SetProjectRoot(root);
                        session.SetInitialScene(initial);
                        session.FeedUIInput({}, {{0, 0}, {1920, 1080}});
                        session.Play(*scene);
                        Require(session.IsActive(), "Test Play failed. " + session.GetLastUpdateError());
                        Advance(session, *scene, 1);
                        row = command(std::to_string(index));
                    }
                    else
                    {
                        Require(frame < limit, "Test timed out after " + std::to_string(limit) + " frames");
                        if (!row.at("events").empty())
                            Input(session, {{"events", row.at("events")}}, owner);
                        Advance(session, *scene, 1);
                        row = command("tick");
                        ++frame;
                    }
                    if (!row.contains("result"))
                        return false;
                }
                catch (const std::exception& error)
                {
                    row = {{"result", "failed"},
                           {"message", error.what()},
                           {"file", row.is_object() ? row.value("file", "") : ""},
                           {"line", row.is_object() ? row.value("line", 0) : 0}};
                }
                if (session.IsActive())
                    session.Stop(*scene);
                scene.reset();
                command("clear");
                if (row.at("result") == "failed")
                {
                    ++failures;
                    auto message = row.value("message", "");
                    if (message.size() > 1024)
                    {
                        size_t end = 1024;
                        while (end && (message[end] & 0xc0) == 0x80)
                            --end;
                        row["message"] = message.substr(0, end);
                    }
                }
                row["name"]    = label;
                row["time_ms"] = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
                rows.push_back(std::move(row));
                ++index;
                frame = 0;
                return false;
            }
            result = {{"tests", rows}, {"failed", failures}, {"truncated", index < tests.size()}};
            return true;
        };
    }
} // namespace Kans
