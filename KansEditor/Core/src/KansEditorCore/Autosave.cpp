#include "KansEditorCore/Autosave.h"
#include <algorithm>
#include <fstream>
#include <set>
#include <utility>
#include <nlohmann/json.hpp>
#include "Kans3D/Asset/Importer/AssetBuildService.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Core/FileSystem/ToolOutput.h"
#include "Kans3D/Plugin/PluginManifest.h"
#include "KansEditorCore/Panels/ContentBrowser/BrowserModel.h"

namespace Kans
{
    namespace
    {
        namespace fs = std::filesystem;
        using Json   = nlohmann::json;

        std::string DigestOf(const std::string& text)
        {
            const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
            return ComputeContentDigest({bytes, bytes + text.size()});
        }

        Json Original(fs::path file, const std::string& kind)
        {
            if (kind == "Import settings" && !file.empty())
                file += ".kmeta";
            if (file.empty() || !fs::exists(file))
                return nullptr;
            FileDigestCache cache;
            auto            result = cache.Digest(file);
            if (const auto* error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
            const auto stamp = cache.Describe(file);
            return {{"size", stamp.Size}, {"time", stamp.WriteTicks}, {"digest", stamp.Digest}};
        }

        void Publish(const fs::path& path, const std::string& text)
        {
            if (auto error = SaveToolText(path, text))
                throw std::runtime_error(error->Message);
        }

        Json Header(std::ifstream& input)
        {
            std::string line;
            if (!std::getline(input, line))
                throw std::runtime_error("Cannot read the autosave header.");
            return Json::parse(line);
        }

        std::string Body(std::ifstream& input, const std::string& digest)
        {
            std::string text {std::istreambuf_iterator<char>(input), {}};
            if (input.bad() || DigestOf(text) != digest)
                throw std::runtime_error("The copy is incomplete or damaged.");
            return text;
        }
    } // namespace

    std::string AutosaveCopy::Read() const
    {
        std::ifstream input(Path, std::ios::binary);
        Header(input);
        return Body(input, Digest);
    }

    Autosave::Autosave(fs::path root, std::function<Clock::time_point()> now) :
        Write(Publish), m_Root(fs::absolute(root).lexically_normal()), m_Folder(m_Root / ".kans-autosave"),
        m_Now(std::move(now)), m_Last(m_Now()), m_Session(SourceAssetID::Generate().ToString())
    {}

    Autosave::~Autosave() { Wait(); }

    void Autosave::Mark(const std::string& session, bool recovering)
    {
        fs::create_directories(m_Folder);
        if (fs::is_symlink(m_Folder))
            throw std::runtime_error("The autosave folder is a link.");
        std::string state = m_PreviousState;
        if (!recovering)
        {
            Json active = Json::array();
            for (const auto& item : m_Previous)
                active.push_back(item.second.Name);
            state = Json {{"through", m_LastTime}, {"active", active}}.dump();
        }
        Write(m_Folder / "session", session + (recovering ? "\nrecovering\n" : "\nediting\n") + state);
    }

    std::vector<AutosaveCopy> Autosave::PendingRecovery()
    {
        std::vector<AutosaveCopy> rows;
        if (fs::exists(m_Folder / "session"))
        {
            std::ifstream mark(m_Folder / "session", std::ios::binary);
            std::string   state;
            if (!std::getline(mark, m_PreviousSession) || !std::getline(mark, state))
                throw std::runtime_error("Cannot read the previous editor session.");
            Interrupted = state == "recovering";
            std::getline(mark, m_PreviousState);
            int64_t               through = 0;
            std::set<std::string> active;
            if (!m_PreviousState.empty())
            {
                const auto previous = Json::parse(m_PreviousState);
                through             = previous.at("through").get<int64_t>();
                active              = previous.at("active").get<std::set<std::string>>();
            }
            std::set<std::pair<fs::path, std::string>> seen;
            for (auto& row : List())
            {
                // A crash between publishing the copy and updating the mark leaves a newer copy.
                if (!active.count(row.Path.filename().u8string()) &&
                    (row.Session != m_PreviousSession || row.Time <= through))
                    continue;
                if (row.Error.empty() && !seen.emplace(row.Kind == "Scene" ? fs::path() : row.File, row.Kind).second)
                    continue;
                row.Selected &= !Interrupted;
                rows.push_back(std::move(row));
            }
        }
        return rows;
    }

    std::vector<AutosaveCopy> Autosave::BeginSession()
    {
        std::vector<AutosaveCopy> rows;
        try
        {
            rows = PendingRecovery();
            if (rows.empty())
                FinishRecovery();
        }
        catch (const std::exception& error)
        {
            Error = error.what();
        }
        return rows;
    }

    void Autosave::BeginRecovery() { Mark(m_PreviousSession, true); }

    void Autosave::KeepRecovered(const AutosaveCopy& copy)
    {
        const auto relative                               = copy.File.lexically_relative(m_Root).generic_u8string();
        m_Previous[DigestOf(copy.Kind + "\n" + relative)] = {copy.Digest, copy.Path.filename().u8string()};
    }

    void Autosave::FinishRecovery()
    {
        m_NeedsMark = true;
        Mark(m_Session, false);
        m_Editing   = true;
        m_NeedsMark = false;
        m_PreviousSession.clear();
    }

    void Autosave::EndSession()
    {
        Wait();
        if (m_PreviousSession.empty() && !fs::is_symlink(m_Folder))
            fs::remove(m_Folder / "session");
    }

    void Autosave::FileMoved(const fs::path& from, const fs::path& to)
    {
        m_Changes.push_back({from, to});
        StartChanges();
    }

    void Autosave::SceneSaved(const fs::path& file)
    {
        m_Changes.push_back({file, {}});
        StartChanges();
    }

    // Serialize path changes with pending captures. A rename can arrive while the writer
    // is still encoding the old path, and neither operation should wait on the UI thread.
    void Autosave::StartChanges()
    {
        if (m_Worker.valid() || m_Changes.empty())
            return;
        try
        {
            m_Worker =
                std::async(std::launch::async, &Autosave::UpdateCopies, this, std::exchange(m_Changes, {}), Write);
        }
        catch (const std::exception& error)
        {
            Error = error.what();
        }
    }

    Autosave::Result Autosave::UpdateCopies(std::vector<Change> changes, const Writer& write)
    {
        Result result;
        if (!fs::exists(m_Folder) || fs::is_symlink(m_Folder))
            return result;
        bool moved = false;
        for (const auto& change : changes)
            moved |= !change.To.empty();
        std::vector<fs::path> paths;
        if (moved)
            for (const auto& entry : fs::directory_iterator(m_Folder))
                if (entry.path().extension() == ".copy" && fs::is_regular_file(entry.symlink_status()))
                    paths.push_back(entry.path());
        for (const auto& path : paths)
        {
            try
            {
                std::ifstream input(path, std::ios::binary);
                auto          header   = Header(input);
                const auto    kind     = header.at("kind").get<std::string>();
                const auto    relative = header.at("file").get<std::string>();
                auto          file     = relative.empty() ? fs::path() : m_Root / fs::u8path(relative);
                for (const auto& change : changes)
                {
                    if (!change.To.empty())
                        if (auto next = Browser::FollowMove(file, change.From, change.To))
                            file = *next;
                }
                const auto updated = file.empty() ? std::string() : file.lexically_relative(m_Root).generic_u8string();
                if (relative == updated)
                    continue;
                if (!file.empty() && (updated.empty() || updated.rfind("../", 0) == 0))
                    throw std::runtime_error("The file moved outside the project.");
                auto body = Body(input, header.at("digest").get<std::string>());
                input.close();
                const auto key    = DigestOf(kind + "\n" + relative);
                const auto newKey = DigestOf(kind + "\n" + updated);
                const auto name   = path.filename().u8string();
                if (name.rfind(key + "-", 0) != 0)
                    throw std::runtime_error("The copy name does not match the original.");
                const auto destination = m_Folder / (newKey + name.substr(key.size()));
                header["file"]         = updated;
                write(destination, header.dump() + "\n" + body);
                if (path != destination)
                    fs::remove(path);
                if (auto previous = m_Previous.extract(key))
                {
                    previous.key()         = newKey;
                    previous.mapped().Name = newKey + previous.mapped().Name.substr(key.size());
                    m_Previous.insert(std::move(previous));
                }
            }
            catch (const std::exception& error)
            {
                result.Error += path.filename().u8string() + ": " + error.what() + "\n";
            }
        }
        bool changed = moved && !m_Previous.empty();
        for (const auto& change : changes)
            if (change.To.empty())
                changed |= m_Previous.erase(
                               DigestOf("Scene\n" + change.From.lexically_relative(m_Root).generic_u8string())) != 0;
        if (m_Editing && changed)
            Mark(m_Session, false);
        return result;
    }

    void Autosave::Wait()
    {
        while (!m_Changes.empty() || m_Worker.valid())
        {
            StartChanges();
            if (!m_Worker.valid())
                break;
            Collect();
        }
    }

    void Autosave::Collect()
    {
        if (!m_Worker.valid())
            return;
        try
        {
            auto result = m_Worker.get();
            if (!result.Error.empty() || result.Saved || result.Marked)
                Error = std::move(result.Error);
            if (result.Saved)
                LastSaved = m_Now();
        }
        catch (const std::exception& error)
        {
            Error = error.what();
        }
    }

    void Autosave::Tick(bool busy, bool force, const std::function<AutosaveBatch()>& capture)
    {
        if (m_Worker.valid() && m_Worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            Collect();
        StartChanges();
        if (!Enabled)
        {
            m_Last    = m_Now();
            m_Pending = false;
            return;
        }
        m_Pending |= force || m_Now() - m_Last >= std::chrono::minutes(Every);
        if (!m_Pending || busy || m_Worker.valid())
            return;
        m_Pending = false;
        m_Last    = m_Now();
        try
        {
            auto batch = capture();
            if (batch.empty() && !m_NeedsMark && m_Previous.empty())
                return;
            m_Worker = std::async(std::launch::async, &Autosave::Save, this, std::move(batch), Copies, Write);
        }
        catch (const std::exception& error)
        {
            Error = error.what();
        }
    }

    Autosave::Result Autosave::Save(AutosaveBatch batch, int copies, const Writer& write)
    {
        Result result;
        if (m_NeedsMark)
        {
            FinishRecovery();
            result.Marked = true;
        }
        fs::create_directories(m_Folder);
        if (fs::is_symlink(m_Folder))
            throw std::runtime_error("The autosave folder is a link.");
        std::map<std::string, Previous> current;
        for (auto& source : batch)
        {
            try
            {
                const auto file     = source.File.empty() ? fs::path() : fs::absolute(source.File).lexically_normal();
                const auto relative = file.lexically_relative(m_Root).generic_u8string();
                if (!file.empty() && (relative.empty() || relative.rfind("../", 0) == 0))
                    throw std::runtime_error("The file is outside the project.");
                const auto key      = DigestOf(source.Kind + "\n" + relative);
                auto       previous = m_Previous.find(key);
                if (previous != m_Previous.end())
                    current[key] = previous->second;
                const auto original = Original(file, source.Kind);
                auto       text     = source.Encode();
                const auto digest   = DigestOf(text);
                if (previous != m_Previous.end() && previous->second.Digest == digest)
                    continue;
                const int64_t now =
                    std::chrono::duration_cast<std::chrono::microseconds>(Timestamp().time_since_epoch()).count();
                const auto time = m_LastTime = now > m_LastTime ? now : m_LastTime + 1;
                Json       header            = {{"file", relative},
                                                {"kind", source.Kind},
                                                {"depth", source.Depth},
                                                {"editor", PluginEngineVersion},
                                                {"time", time},
                                                {"original", original},
                                                {"digest", digest},
                                                {"session", m_Session}};
                const auto name              = key + "-" + std::to_string(time) + "-" + m_Session + ".copy";
                write(m_Folder / name, header.dump() + "\n" + text);
                current[key] = {digest, name};
                result.Saved = true;
                std::vector<fs::path> kept;
                for (const auto& entry : fs::directory_iterator(m_Folder))
                    if (entry.path().extension() == ".copy" &&
                        entry.path().filename().u8string().rfind(key + "-", 0) == 0 &&
                        fs::is_regular_file(entry.symlink_status()))
                        kept.push_back(entry.path());
                std::sort(kept.begin(), kept.end(), std::greater<>());
                for (size_t i = size_t(copies); i < kept.size(); ++i)
                    fs::remove(kept[i]);
            }
            catch (const std::exception& error)
            {
                if (!result.Error.empty())
                    result.Error += "\n";
                result.Error += source.File.filename().u8string() + " (" + source.Kind + "): " + error.what();
            }
        }
        const bool changed = result.Saved || m_Previous.size() != current.size();
        m_Previous         = std::move(current);
        if (m_Editing && changed)
            FinishRecovery();
        return result;
    }

    std::vector<AutosaveCopy> Autosave::List() const
    {
        std::vector<AutosaveCopy> rows;
        if (!fs::exists(m_Folder) || fs::is_symlink(m_Folder))
            return rows;
        for (const auto& entry : fs::directory_iterator(m_Folder))
        {
            if (entry.path().extension() != ".copy" || !fs::is_regular_file(entry.symlink_status()))
                continue;
            auto& row = rows.emplace_back();
            row.Path  = entry.path();
            // Keep even an unreadable header associated with its own session.
            const auto stem      = row.Path.stem().u8string();
            const auto separator = stem.find('-', stem.find('-') + 1);
            if (separator != std::string::npos)
                row.Session = stem.substr(separator + 1);
            try
            {
                std::ifstream input(row.Path, std::ios::binary);
                const auto    header   = Header(input);
                const auto    relative = fs::u8path(header.at("file").get<std::string>());
                if (relative.has_root_path() || std::find(relative.begin(), relative.end(), "..") != relative.end())
                    throw std::runtime_error("Invalid project path.");
                if (!relative.empty())
                    row.File = m_Root / relative;
                row.Kind    = header.at("kind").get<std::string>();
                row.Depth   = header.value("depth", size_t(0));
                row.Time    = header.at("time").get<int64_t>();
                row.Session = header.at("session").get<std::string>();
                row.Digest  = header.at("digest").get<std::string>();
                Body(input, row.Digest);
                const auto original = Original(row.File, row.Kind);
                row.Missing         = !row.File.empty() && !fs::exists(row.File);
                row.Changed         = !row.Missing && original != header.at("original");
                row.Selected        = !row.Changed;
            }
            catch (const std::exception& error)
            {
                row.Selected = false;
                row.Error    = error.what();
            }
        }
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.Time > b.Time; });
        return rows;
    }
} // namespace Kans
