#include "Server.h"

#include <chrono>
#include <fstream>
#include <future>
#include <sstream>
#include <gtest/gtest.h>
#include "Kans3D/Project/RecentProjects.h"
#include "CliProgress.h"
#include "Distribution.h"
#include "Internal.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "Paths.h"
#include "Signing.h"
#include "TestDirectoryLink.h"
#ifndef _WIN32
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

extern "C" unsigned long mz_crc32(unsigned long, const unsigned char*, size_t);

namespace Kans::Hub
{
    using namespace std::chrono_literals;
    fs::path Self;

    // Stored ZIP entries let tests cut the response at an exact data offset.
    using Contents = std::map<std::string, std::string>;
    std::string Zip(const Contents& files)
    {
        auto        word  = [](uint32_t value) { return std::string {char(value), char(value >> 8)}; };
        auto        dword = [&](uint32_t value) { return word(value) + word(value >> 16); };
        std::string data, directory;
        for (const auto& [name, bytes] : files)
        {
            auto size   = uint32_t(bytes.size());
            auto crc    = mz_crc32(0, reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
            auto fields = word(20) + word(2048) + word(0) + dword(0) + dword(uint32_t(crc)) + dword(size) +
                          dword(size) + word(uint32_t(name.size())) + word(0);
            directory += dword(0x02014b50) + word(20) + fields + word(0) + word(0) + word(0) +
                         dword(name == "KansEditor" ? (0100755u << 16) : 0) + dword(uint32_t(data.size())) + name;
            data += dword(0x04034b50) + fields + name + bytes;
        }
        auto count = word(uint32_t(files.size()));
        return data + directory + dword(0x06054b50) + dword(0) + count + count + dword(uint32_t(directory.size())) +
               dword(uint32_t(data.size())) + word(0);
    }

    template<class F>
    void ExpectError(Code code, F operation)
    {
        try
        {
            operation();
            FAIL() << "Expected failure " << int(code);
        }
        catch (const Error& error)
        {
            EXPECT_EQ(error.Reason, code) << error.what();
        }
    }

    class HubFiles : public testing::Test
    {
    protected:
        fs::path Root   = fs::temp_directory_path() / ("Hub-" + SourceAssetID::Generate().ToString());
        fs::path Home   = Root / "User";
        fs::path Target = Root / fs::u8path(u8"引擎 库");
        void     SetUp() override { fs::create_directories(Home); }
        void     TearDown() override
        {
#ifdef _WIN32
            if (Root.native().rfind(L"\\\\", 0) != 0)
            {
                fs::remove_all(fs::path(L"\\\\?\\" + Root.native()));
                return;
            }
#endif
            fs::remove_all(Root);
        }
    };

    class HubDownload : public HubFiles
    {
    protected:
        Server      Web;
        std::string Secret = GenerateKey();
        std::string Pin    = Secret.substr(0, 128);
        Library     Client {Home, Pin};
        Json        Catalog;
        std::string Editor = Distribution::Editor({}).u8string();

        Contents Core(std::string editor = "editor", std::string version = "1.0")
        {
            return {{"version", version + "\n"},
                    {Editor, std::move(editor)},
                    {"Resources/data", "data"},
                    {"KansEditor.ini", "ini"}};
        }
        Json Part(const std::string& name, const Contents& files)
        {
            auto zip = Zip(files);
            Web.Set(name, zip);
            uint64_t size = 0;
            for (const auto& item : files)
                size += item.second.size();
            return {{"url", name},
                    {"size", zip.size()},
                    {"unpacked", size},
                    {"sha256", ComputeContentDigest(zip.data(), zip.size())}};
        }

        void Publish()
        {
            auto bytes = Catalog.dump();
            Web.Set("versions.json", bytes);
            Web.Set("versions.json.sig", Sign(Secret, bytes));
        }

        Json& Engine() { return Catalog["versions"][0]["components"]["engine"][0]; }

        void SetUp() override
        {
            HubFiles::SetUp();
            Client.SetBase(Web.Base);
            auto core       = Part("core.zip", Core(std::string(400000, 'x')));
            auto data       = Part("data.zip", {{u8"内容/场景", "data"}});
            Json components = {{"engine", Json::array({core, data})}};
            for (std::string name : {"symbols", "samples", "nativeaot"})
                components[name] = Json::array({Part(name + ".zip", {{name + "/part", "part"}})});
            Catalog["versions"] = Json::array(
                {Json {{"id", "1.0"}, {"minimumWindows", 0}, {"notes", "Test"}, {"components", components}}});
            Publish();
        }
    };

    TEST_F(HubDownload, SignatureIsCheckedBeforeParsingOrDownloading)
    {
        EXPECT_EQ(Client.Available(), Catalog);
        Web.Set("versions.json.sig", Sign(GenerateKey(), Catalog.dump()));
        ExpectError(Code::Invalid, [&] { Client.Install("1.0", Target); });
        Publish();
        Web.Set("versions.json", Catalog.dump() + " ");
        ExpectError(Code::Invalid, [&] { Client.Install("1.0", Target); });
        EXPECT_EQ(Web.Parts, 0);
        EXPECT_FALSE(fs::exists(Target));
    }

    TEST_F(HubDownload, FullDiskAndPartLimits)
    {
        Engine()["unpacked"] = UINT64_MAX;
        Publish();
        ExpectError(Code::Space, [&] { Client.Install("1.0", Target); });
        Engine()["size"] = uint64_t {2} << 30;
        Publish();
        EXPECT_EQ(Client.Available(), Catalog);
        Engine()["size"] = (uint64_t {2} << 30) + 1;
        Publish();
        ExpectError(Code::Invalid, [&] { Client.Available(); });
        EXPECT_EQ(Web.Parts, 0);
    }

    TEST_F(HubDownload, WrongHashAndTraversalCannotPublish)
    {
        Engine()["sha256"] = std::string(64, '0');
        Publish();
        ExpectError(Code::Invalid, [&] { Client.Install("1.0", Target); });
        EXPECT_EQ(Web.Parts, 3);
        for (std::string file : {"../outside", "C:/outside", "dir\\outside", "CON", ".kans-hub"})
        {
            Engine() = Part("bad.zip", {{file, "damaged"}});
            Publish();
            ExpectError(Code::Invalid, [&] { Client.Install("1.0", Target); });
            EXPECT_TRUE(Client.Installed().empty());
            EXPECT_TRUE(fs::is_empty(Target));
        }
    }

    TEST_F(HubDownload, CliReportsSpeedBetweenChunks)
    {
        Web.Paced = true;
        CliProgress       reporter;
        std::stringstream output;
        const auto        part = Part("core.zip", Core(std::string(50 * 64 * 1024, 'x')));
        Download(part, Web.Base + "/core.zip", Root / "core.zip", [&](const Progress& info) {
            reporter.Write(output, true, info);
            return Action::Continue;
        });

        uint64_t    previous  = 0;
        size_t      advancing = 0;
        std::string line;
        while (std::getline(output, line))
        {
            const auto sample = Json::parse(line);
            if (sample.at("stage") != "download")
                continue;
            const auto bytes = sample.at("bytes").get<uint64_t>();
            if (bytes > 0)
                EXPECT_GT(sample.at("bytesPerSecond").get<uint64_t>(), 0u) << line;
            if (bytes > previous)
                ++advancing;
            previous = bytes;
        }
        EXPECT_GE(advancing, 8u);
    }

    TEST_F(HubDownload, ResumesAfterBrokenConnection)
    {
        Web.BreakOnce    = true;
        uint64_t speed   = 0;
        auto     version = Client.Install("1.0", Target, {}, [&](const Progress& info) {
            if (info.BytesPerSecond)
                speed = info.BytesPerSecond;
            return Action::Continue;
        });
        EXPECT_GT(speed, 0u);
        EXPECT_GE(Web.Ranges, 1);
        EXPECT_EQ(Read(version.Folder / fs::u8path(u8"内容/场景")), "data");
    }

    TEST_F(HubDownload, RestartAndChangedPrefix)
    {
        for (bool corrupt : {false, true})
        {
            Web.Ranges = 0;
            ExpectError(Code::Paused, [&] {
                Client.Install("1.0", Target, {}, [](const Progress& info) {
                    return info.Stage == "download" && info.Bytes ? Action::Pause : Action::Continue;
                });
            });
            auto partial = Home / "Downloads" / Engine()["sha256"].get<std::string>();
            ASSERT_GT(fs::file_size(partial), 0u);
            if (corrupt)
                std::fstream(partial, std::ios::in | std::ios::out | std::ios::binary).put('X');
            auto version = Library(Home, Pin).Install("1.0", Target);
            EXPECT_GT(Web.Ranges, 0);
            EXPECT_TRUE(version.Problem.empty()) << version.Problem;
            Client.Remove("1.0");
        }
    }

    TEST_F(HubDownload, RepairComponentsAndMissingFiles)
    {
        auto first = Client.Install("1.0", Target, {"samples", "symbols", "nativeaot"});
        ASSERT_EQ(first.Components.size(), 4u);
        auto project = Root / "Test.kproj";
        Write(project, "Name: Test\nEngineVersion: 1.0\n");
        Write(Distribution::Editor(first.Folder), std::string(400000, 'y'));
        ExpectError(Code::Invalid, [&] { Client.Open(project); });
        Write(Distribution::Editor(first.Folder), std::string(400000, 'x'));
        Write(first.Folder / "samples/part", "xxxx");
        EXPECT_FALSE(Client.Installed(true).at(0).Problem.empty());
        fs::remove(first.Folder / "version");
        EXPECT_FALSE(Client.Installed().at(0).Problem.empty());
        auto fixed = Client.Repair("1.0");
        EXPECT_EQ(Read(first.Folder / "samples/part"), "xxxx");
        EXPECT_EQ(Read(fixed.Folder / "samples/part"), "part");
        auto reduced = Client.Repair("1.0", {"symbols"});
        EXPECT_FALSE(fs::exists(reduced.Folder / "samples"));
        EXPECT_TRUE(fs::exists(reduced.Folder / "symbols"));
        EXPECT_TRUE(Client.Installed(true).at(0).Problem.empty());
        Client.Remove("1.0");
        EXPECT_EQ(Read(first.Folder / "samples/part"), "xxxx");
    }

    TEST_F(HubDownload, CancelAtEachStageLeavesOldVersion)
    {
        auto old = Client.Install("1.0", Target);
        for (std::string stage :
             {"catalog", "space", "download", "verify", "stage", "unpack", "publish", "commit", "remove"})
        {
            SCOPED_TRACE(stage);
            auto cancel = [&](const Progress& p) { return p.Stage == stage ? Action::Cancel : Action::Continue; };
            ExpectError(Code::Cancelled, [&] {
                if (stage == "remove")
                    Client.Remove("1.0", cancel);
                else
                    Client.Repair("1.0", {}, cancel);
            });
            auto current = Client.Installed(true).at(0);
            EXPECT_EQ(current.Folder, old.Folder);
            EXPECT_TRUE(current.Problem.empty());
            EXPECT_EQ(std::distance(fs::directory_iterator(Target), fs::directory_iterator()), 1);
        }
    }

    TEST_F(HubDownload, TwoWritersCannotPublishTogether)
    {
        std::promise<void> ready, proceed;
        auto               wait    = proceed.get_future();
        auto               writer  = std::async(std::launch::async, [&] {
            return Client.Install("1.0", Target, {}, [&](const Progress& p) {
                if (p.Stage == "stage")
                {
                    ready.set_value();
                    wait.wait();
                }
                return Action::Continue;
            });
        });
        auto               reached = ready.get_future().wait_for(20s);
        if (reached == std::future_status::ready)
            ExpectError(Code::Busy, [&] { Library(Home, Pin).Install("1.0", Target); });
        proceed.set_value();
        EXPECT_TRUE(writer.get().Problem.empty());
        ASSERT_EQ(reached, std::future_status::ready);
    }
} // namespace Kans::Hub

namespace Kans::Hub
{
    int Child(const fs::path& program, Names args)
    {
#ifdef _WIN32
        auto command = EditorProcess::QuoteArgument(program.wstring());
        for (const auto& arg : args)
            command += L" " + EditorProcess::QuoteArgument(fs::u8path(arg).wstring());
        STARTUPINFOW        startup {sizeof(startup)};
        PROCESS_INFORMATION process {};
        if (!CreateProcessW(
                program.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
            throw std::system_error(GetLastError(), std::system_category(), "Start child");
        CloseHandle(process.hThread);
        if (WaitForSingleObject(process.hProcess, 30000) != WAIT_OBJECT_0)
            TerminateProcess(process.hProcess, 99);
        DWORD code = 0;
        GetExitCodeProcess(process.hProcess, &code);
        CloseHandle(process.hProcess);
        return int(code);
#else
        args.insert(args.begin(), program.string());
        std::vector<char*> argv;
        for (auto& arg : args)
            argv.push_back(arg.data());
        argv.push_back(nullptr);
        pid_t pid;
        int   status = posix_spawn(&pid, program.c_str(), nullptr, nullptr, argv.data(), environ);
        if (status)
            throw std::system_error(status, std::generic_category(), "Start child");
        while (waitpid(pid, &status, 0) < 0)
            if (errno != EINTR)
                throw std::system_error(errno, std::generic_category(), "Wait for child");
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    }

    TEST_F(HubDownload, ProcessDeathAtEachStage)
    {
        auto current = Client.Install("1.0", Target);
        for (std::string stage :
             {"catalog", "space", "download", "verify", "stage", "unpack", "publish", "commit", "remove"})
        {
            SCOPED_TRACE(stage);
            EXPECT_EQ(Child(Self, {"--cut", Home.u8string(), Pin, stage}), 42);
            auto after = Client.Installed(true).at(0);
            EXPECT_EQ(after.Folder, current.Folder);
            EXPECT_TRUE(after.Problem.empty()) << after.Problem;
            current = Client.Repair("1.0");
            EXPECT_TRUE(current.Problem.empty());
            EXPECT_EQ(std::distance(fs::directory_iterator(Target), fs::directory_iterator()), 1);
        }
        EXPECT_GT(Web.Ranges, 0);
    }

    TEST_F(HubDownload, RunningEditorCannotBeRemovedOrRepaired)
    {
        Engine() = Part("core.zip", Core(Read(Self)));
        Publish();
        auto version = Client.Install("1.0", Target);
        auto program = Distribution::Editor(version.Folder);
        auto project = Root / "Game" / "Test.kproj";
        fs::create_directory(project.parent_path());
        Write(project, "Name: Test\nEngineVersion: 1.0\n");
        EXPECT_EQ(Client.Open(project), program);
        auto ready = Root / "Game" / "ready";
        for (int i = 0; i < 500 && !fs::exists(ready); ++i)
            std::this_thread::sleep_for(10ms);
        ASSERT_TRUE(fs::exists(ready));
        ExpectError(Code::Busy, [&] { Client.Remove("1.0"); });
        ExpectError(Code::Busy, [&] { Client.Repair("1.0"); });
        EXPECT_EQ(Client.Installed().size(), 1u);
        Write(Root / "Game" / "stop", "1");
        for (int i = 0; i < 500; ++i)
        {
            try
            {
                Client.Remove("1.0");
                break;
            }
            catch (const Error& error)
            {
                if (error.Reason != Code::Busy)
                    throw;
                std::this_thread::sleep_for(10ms);
            }
        }
        EXPECT_TRUE(Client.Installed().empty());
    }
} // namespace Kans::Hub

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    using namespace Kans::Hub;
    Self = fs::absolute(argv[0]);
    if ((argc == 5 || argc == 6) && fs::path(argv[1]) == "--cut")
    {
        Library library(argv[2], fs::path(argv[3]).u8string());
        auto    stage = fs::path(argv[4]).u8string();
        auto    cut   = [&](const Progress& info) {
            if (info.Stage == stage && (stage != "download" || info.Bytes) && (stage != "unpack" || info.Bytes))
                std::_Exit(42);
            return Action::Continue;
        };
        if (argc == 6)
            library.Install("1.0", argv[5], {}, cut);
        else if (stage == "remove")
            library.Remove("1.0", cut);
        else
            library.Repair("1.0", {}, cut);
        return 1;
    }
    if (argc == 3 && fs::path(argv[1]) == "--project")
    {
        auto root = fs::path(argv[2]).parent_path();
        std::cout << "editor stdout" << std::endl;
        std::cerr << "editor stderr" << std::endl;
#ifdef _WIN32
        Write(root / "ready", std::to_string(GetCurrentProcessId()));
#else
        Write(root / "ready", Self.u8string());
#endif
        for (int i = 0; i < 1000 && !fs::exists(root / "stop"); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        Write(root / "done", "1");
        return 0;
    }
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

namespace Kans::Hub
{
    TEST_F(HubFiles, TemplatesProjectsPicturesAndMissing)
    {
        Library client(Home);
        auto    templates = client.Templates(KANS_TEST_TEMPLATE_DIR);
        ASSERT_EQ(templates.at(0).at("name"), "Blank");
        auto file = client.Create(fs::path(KANS_TEST_TEMPLATE_DIR) / "Blank", Target, u8"游戏");
        ASSERT_TRUE(fs::exists(file));
        EXPECT_EQ(Read(file).find("EngineVersion"), std::string::npos);
        EXPECT_EQ(Read(file).find("EngineBuild"), std::string::npos);
        auto root = file.parent_path();
        fs::create_directories(root / "Cache");
        Write(root / "Cache" / "Thumbnail.png", "image");
        Write(file, Read(file) + "\nEngineVersion: 3.1\n");
        client.Add(root);
        auto list = client.Projects();
        ASSERT_EQ(list.size(), 1u);
        EXPECT_EQ(list[0].Name, u8"游戏");
        EXPECT_EQ(list[0].Engine, "3.1");
        EXPECT_EQ(list[0].Picture, root / "Cache" / "Thumbnail.png");
        EXPECT_FALSE(list[0].Missing);
        client.Forget(file);
        EXPECT_TRUE(client.Projects().empty());
        EXPECT_TRUE(fs::exists(file));
        client.Add(file);
        fs::remove(file);
        EXPECT_TRUE(client.Projects().at(0).Missing);
    }

    TEST_F(HubFiles, TemplateKeepsEngineIdentity)
    {
        Library    client(Home);
        const auto source = Root / "Template";
        fs::create_directory(source);
        for (const std::string id : {"0.8.3", "9.2.7", "stable", "dev", "1.0", "01.2.3", "1.2.3-beta"})
        {
            SCOPED_TRACE(id);
            Write(source / "Game.kproj", "Name: Game\nEngineVersion: " + id + "\nEngineBuild: original\n");
            const auto file = client.Create(source, Target, "Game-" + id);
            EXPECT_EQ(Distribution::ProjectVersion(file), id);
            EXPECT_NE(Read(file).find("EngineBuild: original"), std::string::npos);
            client.Add(file);
        }
        const auto list = client.Projects();
        ASSERT_EQ(list.size(), 7u);
        for (const auto& item : list)
        {
            EXPECT_TRUE(item.Problem.empty()) << item.Problem;
            EXPECT_EQ(item.Name, "Game-" + item.Engine);
        }
        Write(source / "Game.kproj", "Name: Game\nEngineVersion: ''\nEngineBuild: ''\n");
        const auto empty = Read(client.Create(source, Target, "Empty"));
        EXPECT_NE(empty.find("EngineVersion: \"\""), std::string::npos);
        EXPECT_NE(empty.find("EngineBuild: \"\""), std::string::npos);
    }

    TEST_F(HubFiles, SourceAndInstalledRecents)
    {
        const auto source = Root / "Source";
        fs::create_directory(source);
        const auto file = source / "Game.kproj";
        Write(file, "Name: Game\n");
        CreateTestDirectoryLink(source, Root / "Alias");
        RecentProjects editor(Home / "recent-projects.yaml");
        RecentProjects older(Home / "0.9.0/recent-projects.yaml");
        RecentProjects newer(Home / "2.0.0/recent-projects.yaml");
        editor.Touch(file, "Game", 3);
        editor.Touch(Root / "Source.kproj", "Source", 4);
        older.Touch(Root / "Old.kproj", "Old", 8);
        older.Touch(Root / "Alias/Game.kproj", "Alias", 9);
        for (int i = 0; i < 25; ++i)
            newer.Touch(Root / (std::to_string(i) + ".kproj"), "Other", 1);
        newer.Touch(file, "Game", 5);
        ASSERT_FALSE(editor.Save());
        ASSERT_FALSE(older.Save());
        ASSERT_FALSE(newer.Save());
        Library client(Home);
        client.Add(file);
        auto list = client.Projects();
        ASSERT_EQ(list.size(), 28u);
        EXPECT_EQ(list[0].File, file);
        EXPECT_EQ(list[0].LastOpened, 9);
        EXPECT_EQ(list[1].Name, "Old");
        EXPECT_EQ(list[2].Name, "Source");
        client.Forget(file);
        EXPECT_EQ(client.Projects().size(), 27u);
        older.Touch(Root / "Extra.kproj", "Extra", 10);
        ASSERT_FALSE(older.Save());
        list = client.Projects();
        ASSERT_EQ(list.size(), 28u);
        EXPECT_EQ(list.front().Name, "Extra");
        EXPECT_TRUE(fs::exists(file));
        Write(Home / "2.0.0/recent-projects.yaml", "broken");
        ExpectError(Code::Io, [&] { client.Forget(Root / "Extra.kproj"); });
        list = client.Projects();
        ASSERT_EQ(list.size(), 3u);
        EXPECT_FALSE(list.front().Problem.empty());
        EXPECT_EQ(list[1].Name, "Old");
        EXPECT_EQ(list[2].Name, "Source");
    }

    TEST_F(HubFiles, TwoHubsAndAStaleEditor)
    {
        const auto     path = Home / "recent-projects.yaml";
        auto           a = Root / "a.kproj", b = Root / "b.kproj", c = Root / "c.kproj";
        RecentProjects editor(path);
        editor.Touch(a, "A", 1);
        ASSERT_FALSE(editor.Save());
        RecentProjects left(path, 0), right(path, 0);
        ASSERT_FALSE(left.Load());
        ASSERT_FALSE(right.Load());
        left.Remove(a);
        right.Touch(b, "B", 2);
        auto first  = std::async(std::launch::async, [&] { return left.Save(); });
        auto second = std::async(std::launch::async, [&] { return right.Save(); });
        ASSERT_FALSE(first.get());
        ASSERT_FALSE(second.get());
        editor.Touch(c, "C", 3);
        ASSERT_FALSE(editor.Save());
        auto list = Library(Home).Projects();
        ASSERT_EQ(list.size(), 2u);
        EXPECT_EQ(list[0].Name, "C");
        EXPECT_EQ(list[1].Name, "B");
    }

    TEST_F(HubFiles, TenThousandOldRecordsSurviveEditorSave)
    {
        auto          path = Home / "recent-projects.yaml";
        std::ofstream out(path);
        out << "- {Name: Invalid}\n";
        for (int i = 0; i < 10000; ++i)
            out << "- {ProjectFile: '" << Root.generic_u8string() << "/" << i << ".kproj', Name: Project" << i
                << ", LastOpened: " << i << "}\n";
        out.close();
        auto before  = std::chrono::steady_clock::now();
        auto list    = Library(Home).Projects();
        auto elapsed = std::chrono::steady_clock::now() - before;
        std::cout << "10000 projects in " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()
                  << " ms\n";
        ASSERT_EQ(list.size(), 10000u);
        EXPECT_EQ(list.front().LastOpened, 9999);
        EXPECT_TRUE(list.back().Missing);
        RecentProjects editor(path);
        ASSERT_FALSE(editor.Load());
        ASSERT_EQ(editor.Entries().size(), 20u);
        editor.Touch(Root / "new.kproj", "New", 10000);
        ASSERT_FALSE(editor.Save());
        EXPECT_EQ(Library(Home).Projects().size(), 10001u);
    }

    void WaitForEditorExit(const fs::path& root)
    {
        for (int i = 0; i < 500 && !fs::exists(root / "done"); ++i)
            std::this_thread::sleep_for(10ms);
        ASSERT_TRUE(fs::exists(root / "done"));
#ifdef _WIN32
        // The image remains locked through CRT shutdown, after the last test marker.
        HANDLE editor = OpenProcess(SYNCHRONIZE, FALSE, std::stoul(Read(root / "ready")));
        if (editor)
        {
            EXPECT_EQ(WaitForSingleObject(editor, 5000), WAIT_OBJECT_0);
            CloseHandle(editor);
        }
        else
            EXPECT_EQ(GetLastError(), ERROR_INVALID_PARAMETER);
#endif
    }

    TEST_F(HubFiles, OpensLegacyGuidRelease)
    {
        const std::string id = "{D66D7B92-5C10-47FB-AB76-63CA2FC5ED09}";
        Library           client(Home);
        fs::create_directories(Target / "Resources");
        Write(Target / "KansEditor.ini", "ini");
        const auto program = Distribution::Editor(Target);
        fs::copy_file(Self, program);
        Write(Target / "version", id + "\r\n");
        const auto engine = client.Locate(Target);
        ASSERT_EQ(engine.Id, id);
        ASSERT_TRUE(engine.Problem.empty()) << engine.Problem;

        const auto file = Root / "Game.kproj";
        const auto text = "Name: Game\nEngineVersion: '" + id + "'\n";
        Write(file, text);
        Write(Root / "stop", "1");
        ASSERT_EQ(client.Open(file), program);
        WaitForEditorExit(Root);
        EXPECT_EQ(client.Projects().at(0).Engine, id);
        EXPECT_EQ(Read(file), text);
    }

    TEST_F(HubFiles, RejectsBrokenVersionMetadata)
    {
        fs::create_directory(Target);
        for (const auto* bytes : {"{",
                                  "{}",
                                  "{version: 1}",
                                  R"({"version":})",
                                  R"({"build":"abc"})",
                                  R"({"version":""})",
                                  R"({"version":42})"})
        {
            SCOPED_TRACE(bytes);
            Write(Target / "version", bytes);
            ExpectError(Code::Invalid, [&] { Distribution::VersionFile(Target); });
        }
    }

    TEST_F(HubFiles, OpensWithInstalledRelease)
    {
        Library client(Home);
        fs::create_directories(Target / "Resources");
        Write(Target / "KansEditor.ini", "ini");
        const auto program = Distribution::Editor(Target);
        fs::copy_file(Self, program);
        Write(Target / "version", "{\n  \"version\": \"3.2.5\",\n  \"build\": \"installed\"\n}");
        ASSERT_EQ(client.Locate(Target).Id, "3.2.5");
        for (const std::string id : {"3.2.5", "3.2.9", "3.2", "2.9.0", "3.10.0"})
        {
            SCOPED_TRACE(id);
            const auto root = Root / id;
            fs::create_directory(root);
            const auto file = root / "Game.kproj";
            const auto text = "Name: Game\nEngineVersion: " + id + "\nEngineBuild: original\n";
            Write(file, text);
            Write(root / "stop", "1");
            if (id == "3.10.0")
            {
                ExpectError(Code::Invalid, [&] { client.Open(file, "3.2.5"); });
                EXPECT_FALSE(fs::exists(root / "ready"));
            }
            else
            {
                EXPECT_EQ(client.Open(root, id == "2.9.0" ? "3.2.5" : ""), program);
                WaitForEditorExit(root);
            }
            EXPECT_EQ(Read(file), text);
        }
        Write(Target / "version", "{\"version\":[]}");
        ExpectError(Code::Invalid, [&] { Distribution::VersionFile(Target); });
    }

    TEST_F(HubFiles, LocalBuildsAndOpenWithAnotherVersion)
    {
        Library client(Home);
        auto    project = Root / "Test" / "Project.kproj";
        fs::create_directories(project.parent_path());
        Write(project, "Name: Game\nEngineVersion: stable\n");
        auto source = Root / "Local Build";
        auto stable = Root / "Stable";
        fs::create_directories(source / "Resources");
        Write(source / "KansEditor.ini", "ini");
        fs::create_directory(stable);
        fs::copy_file(Self, Distribution::Editor(source));
        Write(stable / "version", "stable\n");
        EXPECT_FALSE(client.Locate(stable).Problem.empty());
        EXPECT_TRUE(client.Locate(source, "dev").Problem.empty());
        ExpectError(Code::Invalid, [&] { client.Open(project); });
        Write(project.parent_path() / "stop", "1");
        EXPECT_EQ(client.Open(project, "dev"), Distribution::Editor(source));
        WaitForEditorExit(project.parent_path());
        EXPECT_GT(client.Projects().at(0).LastOpened, 0);
        EXPECT_EQ(client.Installed().size(), 2u);
        client.Remove("dev");
        EXPECT_TRUE(fs::exists(Distribution::Editor(source)));
        EXPECT_EQ(Read(project), "Name: Game\nEngineVersion: stable\n");
    }

    TEST_F(HubDownload, LongChinesePaths)
    {
        auto parent = Target;
        for (int i = 0; i < 6; ++i)
            parent /= fs::u8path(u8"版本测试 " + std::string(44, 'a'));
        auto version = Client.Install("1.0", parent);
        EXPECT_TRUE(version.Problem.empty()) << version.Problem;
        EXPECT_EQ(Read(version.Folder / fs::u8path(u8"内容/场景")), "data");
        Client.Remove("1.0");
        EXPECT_TRUE(fs::is_empty(Absolute(parent)));
        auto file = Client.Create(fs::path(KANS_TEST_TEMPLATE_DIR) / "Blank", parent, u8"新项目");
        EXPECT_EQ(Client.Projects().at(0).File, file);
        EXPECT_FALSE(Client.Projects().at(0).Missing);
        fs::remove_all(file.parent_path());
        while (parent != Target)
        {
            fs::remove(Absolute(parent));
            parent = parent.parent_path();
        }
    }

    TEST_F(HubFiles, CommandLineExitCodesAndStartup)
    {
        auto invoke = [&](Names args) {
            args.insert(args.begin(), {"--home", Home.u8string(), "--json"});
            return Child(HUB_CLI, args);
        };
        auto before = std::chrono::steady_clock::now();
        for (int i = 0; i < 10; ++i)
            ASSERT_EQ(invoke({"installed"}), 0);
        auto elapsed = std::chrono::steady_clock::now() - before;
        std::cout << "CLI average " << std::chrono::duration<double, std::milli>(elapsed).count() / 10 << " ms\n";
        EXPECT_LT(elapsed, 10s);
        EXPECT_EQ(invoke({"bad"}), int(Code::Usage));
        EXPECT_EQ(invoke({"open", "missing.kproj"}), int(Code::Invalid));
        auto signal = (Home / "control").u8string();
        EXPECT_EQ(invoke({"pause", signal}), 0);
        EXPECT_EQ(Read(Home / "control"), "pause");
        EXPECT_EQ(invoke({"resume", signal}), 0);
        EXPECT_FALSE(fs::exists(Home / "control"));
        EXPECT_EQ(invoke({"new", (fs::path(KANS_TEST_TEMPLATE_DIR) / "Blank").u8string(), Target.u8string(), "Test"}),
                  0);
        EXPECT_EQ(Library(Home).Projects().size(), 1u);
    }
} // namespace Kans::Hub

namespace Kans::Hub
{
    TEST_F(HubFiles, DirectoryAliasDeduplicatesBeforeAndAfterSaving)
    {
        auto directory = Root / "Source";
        fs::create_directory(directory);
        auto file = directory / "Test.kproj";
        Write(file, "Name: Test\n");
        CreateTestDirectoryLink(directory, Root / "Alias");
        RecentProjects recent(Home / "recent-projects.yaml");
        recent.Touch(file, "Original", 1);
        recent.Touch(Root / "Alias" / "Test.kproj", "Reopened", 2);
        ASSERT_EQ(recent.Entries().size(), 1u);
        ASSERT_FALSE(recent.Save());
        ASSERT_FALSE(recent.Load());
        ASSERT_EQ(recent.Entries().size(), 1u);
        EXPECT_EQ(recent.Entries().front().ProjectFile, file);
        EXPECT_EQ(recent.Entries().front().Name, "Reopened");
        Library(Home).Add(file);
        EXPECT_EQ(Library(Home).Projects().at(0).LastOpened, 2);
    }

    TEST_F(HubDownload, TwoVersionsAndOneDamagedRecord)
    {
        auto first                         = Client.Install("1.0", Target);
        auto release                       = Catalog["versions"][0];
        release["id"]                      = "2.0";
        release["components"]["engine"][0] = Part("second.zip", Core("editor", "2.0"));
        Catalog["versions"].push_back(release);
        Publish();
        auto second = Client.Install("2.0", Target);
        ASSERT_NE(first.Folder, second.Folder);
        fs::remove(Distribution::Editor(first.Folder));
        auto versions = Client.Installed(true);
        ASSERT_EQ(versions.size(), 2u);
        EXPECT_FALSE(versions[0].Problem.empty());
        EXPECT_TRUE(versions[1].Problem.empty());
        Client.Remove("1.0");
        EXPECT_EQ(Read(Distribution::Editor(second.Folder)), "editor");
        Write(second.Folder / ".kans-hub", "wrong marker");
        Client.Remove("2.0");
        EXPECT_TRUE(fs::exists(second.Folder));
        EXPECT_TRUE(Client.Installed().empty());
    }

    TEST_F(HubDownload, UnsignedSettingsCannotChooseAnUntrustedRelease)
    {
        ExpectError(Code::Invalid, [&] { Client.SetBase("http://example.invalid"); });
        EXPECT_EQ(Client.Base(), Web.Base);
        ExpectError(Code::Invalid, [&] { Library(Home).Available(); });
        EXPECT_EQ(Web.Parts, 0);
        Engine()["url"] = "http://example.invalid";
        Publish();
        ExpectError(Code::Invalid, [&] { Client.Available(); });
    }

    TEST_F(HubDownload, MissingEngineAndInterruptedNewInstallation)
    {
        Engine() = Part("missing.zip", {{"version", "1.0"}});
        Publish();
        ExpectError(Code::Invalid, [&] { Client.Install("1.0", Target); });
        EXPECT_TRUE(Client.Installed().empty());
        EXPECT_TRUE(fs::is_empty(Target));
        Engine() = Part("good.zip", Core());
        Publish();
        for (std::string stage : {"stage", "publish", "commit"})
        {
            SCOPED_TRACE(stage);
            EXPECT_EQ(Child(Self, {"--cut", Home.u8string(), Pin, stage, Target.u8string()}), 42);
            EXPECT_TRUE(Client.Installed().empty());
            auto version = Client.Install("1.0", Target);
            EXPECT_TRUE(version.Problem.empty());
            Client.Remove("1.0");
            EXPECT_TRUE(fs::is_empty(Target));
        }
    }
} // namespace Kans::Hub

namespace Kans::Hub
{
    TEST_F(HubDownload, PreservesWorkAndRejectsNestedInstall)
    {
        auto other                       = Catalog["versions"][0];
        other["id"]                      = "2.0";
        other["components"]["engine"][0] = Part("two.zip", Core("editor", "2.0"));
        Catalog["versions"].push_back(other);
        Publish();
        for (int mode : {0, 1, 2})
        {
            SCOPED_TRACE(mode);
            auto folder = Client.Install("1.0", Target, {"samples"}).Folder;
            Write(folder / "samples/part", "edit");
            Write(folder / "samples/new.asset", "user");
            fs::create_directory(folder / "Game");
            Write(folder / "Game/Game.kproj", "Name: Game");
            ExpectError(Code::Invalid, [&] { Client.Install("2.0", folder / "nested"); });
            EXPECT_FALSE(fs::exists(folder / "nested"));
            if (mode == 0)
                EXPECT_EQ(Client.Repair("1.0").PreservedFolder, folder);
            if (mode == 1)
                EXPECT_EQ(Client.Repair("1.0", {"engine"}).PreservedFolder, folder);
            auto preserved = Client.Remove("1.0");
            if (mode == 2)
                EXPECT_EQ(preserved, folder);
            ASSERT_TRUE(fs::exists(folder / "samples/new.asset"));
            EXPECT_EQ(Read(folder / "samples/part"), "edit");
            EXPECT_EQ(Read(folder / "samples/new.asset"), "user");
            EXPECT_EQ(Read(folder / "Game/Game.kproj"), "Name: Game");
        }
    }

    TEST_F(HubDownload, MissingStartupFiles)
    {
        auto file = Root / "Game.kproj";
        Write(file, "Name: Game\nEngineVersion: 1.0\n");
        Client.Add(file);
        Write(Root / "stop", "1");
        for (std::string missing : {"Resources/data", "KansEditor.ini"})
        {
            SCOPED_TRACE(missing);
            auto contents = Core(Read(Self));
            contents.erase(missing);
            auto dir = Target / fs::u8path(missing).filename();
            fs::create_directories(dir);
            for (const auto& [name, bytes] : contents)
            {
                fs::create_directories((dir / name).parent_path());
                Write(dir / name, bytes);
            }
#ifndef _WIN32
            fs::permissions(dir / Editor, fs::perms::owner_exec, fs::perm_options::add);
#endif
            EXPECT_FALSE(Client.Locate(dir).Problem.empty());
            EXPECT_FALSE(Client.Installed(true).front().Problem.empty());
            ExpectError(Code::Invalid, [&] { Client.Open(file); });
            EXPECT_FALSE(fs::exists(Root / "ready"));
            EXPECT_EQ(Client.Projects().at(0).LastOpened, 0);
            Client.Remove("1.0");
            Engine() = Part("core.zip", contents);
            Publish();
            ExpectError(Code::Invalid, [&] { Client.Install("1.0", Target); });
            ASSERT_TRUE(Client.Installed().empty());
        }
#ifndef _WIN32
        auto dir = Target / "nonexec";
        fs::create_directories(dir / "Resources");
        for (const auto& [name, bytes] : Core())
            Write(dir / name, bytes);
        EXPECT_FALSE(Client.Locate(dir).Problem.empty());
#endif
    }

    TEST_F(HubDownload, DamagedMarkerDoesNotTrapVersion)
    {
        for (bool missing : {false, true})
            for (bool repair : {false, true})
            {
                auto dir = Client.Install("1.0", Target).Folder;
                Write(dir / "private", "keep");
                if (missing)
                    fs::remove(dir / ".kans-hub");
                else
                    Write(dir / ".kans-hub", "corrupt");
                EXPECT_FALSE(Client.Installed().front().Problem.empty());
                if (repair)
                {
                    auto fixed = Client.Repair("1.0");
                    EXPECT_TRUE(fixed.Problem.empty());
                    EXPECT_EQ(fixed.PreservedFolder, dir);
                }
                auto preserved = Client.Remove("1.0");
                if (!repair)
                    EXPECT_EQ(preserved, dir);
                EXPECT_EQ(Read(dir / "private"), "keep");
                EXPECT_TRUE(fs::exists(dir / Editor));
                EXPECT_TRUE(Client.Installed().empty());
            }
    }

    TEST_F(HubDownload, StopWhileWaitingForHeadersAndBody)
    {
        for (int point : {1, 2})
            for (auto action : {Action::Pause, Action::Cancel})
            {
                SCOPED_TRACE(point);
                auto partial = Home / "Downloads" / Engine()["sha256"].get<std::string>();
                fs::remove(partial);
                std::atomic<bool> stop {false};
                Web.Stall     = point;
                auto transfer = std::async(std::launch::async, [&] {
                    try
                    {
                        Client.Install("1.0", Target, {}, [&](const Progress&) {
                            return stop.load() ? action : Action::Continue;
                        });
                    }
                    catch (const Error& error)
                    {
                        return int(error.Reason);
                    }
                    return 0;
                });
                for (int i = 0; i < 500 && !Web.Waiting; ++i)
                    std::this_thread::sleep_for(10ms);
                EXPECT_TRUE(Web.Waiting);
                if (point == 2)
                    std::this_thread::sleep_for(150ms);
                stop        = true;
                auto status = transfer.wait_for(2s);
                Web.Stall   = 0;
                EXPECT_EQ(status, std::future_status::ready);
                EXPECT_EQ(transfer.get(), int(action == Action::Cancel ? Code::Cancelled : Code::Paused));
                if (action == Action::Cancel)
                    EXPECT_FALSE(fs::exists(partial));
                else if (point == 2)
                    EXPECT_EQ(fs::file_size(partial), 65536u);
                for (int i = 0; i < 200 && Web.Waiting; ++i)
                    std::this_thread::sleep_for(5ms);
            }
    }

    TEST(HubSetup, LinuxPackagesAndOptionalHub)
    {
        auto root  = fs::path(KANS_TEST_EDITOR_RESOURCE_DIR).parent_path().parent_path();
        auto setup = Read(root / "script/Setup.py");
        for (auto text : {"check_pkgconfig(\"openssl\")",
                          "check_pkgconfig(\"libcurl\")",
                          "libssl-dev",
                          "libcurl4-openssl-dev",
                          "openssl-devel",
                          "libcurl-devel",
                          "\"pacman\": \"curl\"",
                          "\"pacman\": \"openssl\""})
            EXPECT_NE(setup.find(text), std::string::npos) << text;
        auto cmake = Read(root / "KansHub/CMakeLists.txt");
        EXPECT_LT(cmake.find("if(NOT KANS_BUILD_HUB)"), cmake.find("find_package(OpenSSL"));
    }
} // namespace Kans::Hub

namespace Kans::Hub
{
    TEST_F(HubDownload, PendingFolderCannotBeLocatedBeforeRecovery)
    {
        ASSERT_EQ(Child(Self, {"--cut", Home.u8string(), Pin, "commit", Target.u8string()}), 42);
        auto folder = fs::directory_iterator(Target)->path();
        ExpectError(Code::Invalid, [&] { Client.Locate(folder); });
        EXPECT_TRUE(Client.Installed().empty());
        EXPECT_TRUE(Client.Install("1.0", Target).Problem.empty());
    }

    TEST_F(HubFiles, CapturedOpenEndsBeforeEditorExits)
    {
        fs::create_directories(Target / "Resources");
        Write(Target / "KansEditor.ini", "ini");
        auto program = Distribution::Editor(Target);
        fs::copy_file(Self, program);
        Library(Home).Locate(Target, "dev");
        auto project = Root / "Game.kproj";
        Write(project, "Name: Game\nEngineVersion: dev\n");
        Names args {HUB_CLI, "--json", "--home", Home.u8string(), "open", project.u8string()};
#ifdef _WIN32
        HANDLE              reader, writer;
        SECURITY_ATTRIBUTES security {sizeof(security), nullptr, TRUE};
        ASSERT_TRUE(CreatePipe(&reader, &writer, &security, 0));
        ASSERT_TRUE(SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0));
        STARTUPINFOW startup {sizeof(startup)};
        startup.dwFlags    = STARTF_USESTDHANDLES;
        startup.hStdOutput = startup.hStdError = writer;
        PROCESS_INFORMATION process {};
        std::wstring        command;
        for (const auto& arg : args)
            command += EditorProcess::QuoteArgument(fs::u8path(arg).wstring()) + L" ";
        ASSERT_TRUE(
            CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process));
        CloseHandle(writer);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
#else
        int ends[2];
        ASSERT_EQ(pipe(ends), 0);
        auto                       reader = ends[0];
        posix_spawn_file_actions_t actions;
        ASSERT_EQ(posix_spawn_file_actions_init(&actions), 0);
        ASSERT_EQ(posix_spawn_file_actions_addclose(&actions, reader), 0);
        ASSERT_EQ(posix_spawn_file_actions_adddup2(&actions, ends[1], 1), 0);
        ASSERT_EQ(posix_spawn_file_actions_adddup2(&actions, ends[1], 2), 0);
        ASSERT_EQ(posix_spawn_file_actions_addclose(&actions, ends[1]), 0);
        std::vector<char*> argv;
        for (auto& arg : args)
            argv.push_back(arg.data());
        argv.push_back(nullptr);
        pid_t pid;
        ASSERT_EQ(posix_spawn(&pid, HUB_CLI, &actions, nullptr, argv.data(), environ), 0);
        posix_spawn_file_actions_destroy(&actions);
        close(ends[1]);
#endif
        auto captured = std::async(std::launch::async, [reader] {
            std::string result;
            char        buffer[1024];
#ifdef _WIN32
            DWORD count;
            while (ReadFile(reader, buffer, sizeof(buffer), &count, nullptr) && count)
                result.append(buffer, count);
            CloseHandle(reader);
#else
            ssize_t count;
            while((count=read(reader,buffer,sizeof(buffer)))>0)
                result.append(buffer,count);
            close(reader);
#endif
            return result;
        });
        for (int i = 0; i < 500 && !fs::exists(Root / "ready"); ++i)
            std::this_thread::sleep_for(10ms);
        EXPECT_TRUE(fs::exists(Root / "ready"));
        EXPECT_EQ(captured.wait_for(2s), std::future_status::ready);
        EXPECT_FALSE(fs::exists(Root / "done"));
        Write(Root / "stop", "1");
        WaitForEditorExit(Root);
#ifndef _WIN32
        int status;
        EXPECT_EQ(waitpid(pid, &status, 0), pid);
        EXPECT_EQ(status, 0);
#endif
        EXPECT_EQ(Json::parse(captured.get()), program.u8string());
    }
} // namespace Kans::Hub
