#include "KansEditorCore/Panels/ContentBrowser/BrowserModel.h"
#include <algorithm>
#include <cctype>
#include <tuple>

namespace Kans::Browser
{
    std::string Lowercase(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return text;
    }

    AssetKind KindOf(const fs::path& path, bool directory)
    {
        if (directory)
            return AssetKind::Folder;
        const auto extension = Lowercase(path.extension().u8string());
        static const std::map<std::string, AssetKind> kinds     = {
            {".obj", AssetKind::Model},
            {".fbx", AssetKind::Model},
            {".gltf", AssetKind::Model},
            {".glb", AssetKind::Model},
            {".dae", AssetKind::Model},
            {".3ds", AssetKind::Model},
            {".pmx", AssetKind::Model},
            {".blend", AssetKind::Model},
            {".png", AssetKind::Texture},
            {".jpg", AssetKind::Texture},
            {".jpeg", AssetKind::Texture},
            {".bmp", AssetKind::Texture},
            {".tga", AssetKind::Texture},
            {".dds", AssetKind::Texture},
            {".ktex", AssetKind::Texture},
            {".hdr", AssetKind::Texture},
            {".material", AssetKind::Material},
            {".matparams", AssetKind::Material},
            {".mtl", AssetKind::Material},
            {".shaderprog", AssetKind::Shader},
            {".vert", AssetKind::Shader},
            {".frag", AssetKind::Shader},
            {".comp", AssetKind::Shader},
            {".glsl", AssetKind::Shader},
            {".kans", AssetKind::Scene},
            {".wav", AssetKind::Audio},
            {".audioevent", AssetKind::AudioEvent},
            {".retarget", AssetKind::RetargetProfile},
            {".animclip", AssetKind::AnimationClip},
            {".volume", AssetKind::VolumeProfile},
            {".audioattenuation", AssetKind::AudioAttenuation},
            {".sofa", AssetKind::AudioHRTF},
            {".musicset", AssetKind::MusicSet},
            {".ogg", AssetKind::Audio},
            {".mp3", AssetKind::Audio},
            {".flac", AssetKind::Audio},
            {".ttf", AssetKind::Font},
            {".otf", AssetKind::Font},
            {".ttc", AssetKind::Font},
            {".otc", AssetKind::Font},
            {".kui", AssetKind::UI},
            {".prefab", AssetKind::Prefab},
            {".kstrings", AssetKind::StringTable},
            {".kuistyle", AssetKind::UIStyle},
            {".timeline", AssetKind::Timeline},
            {".action", AssetKind::Action},
            {".expression", AssetKind::Expression},
            {".rendertexture", AssetKind::Texture},
            {".physmat", AssetKind::PhysicsMaterial},
            {".cloth", AssetKind::Cloth},
            {".ragdoll", AssetKind::Ragdoll},
            {".mp4", AssetKind::Video},
            {".mov", AssetKind::Video},
            {".mkv", AssetKind::Video},
            {".webm", AssetKind::Video},
            {".vfxsystem", AssetKind::VFX},
            {".vfxemitter", AssetKind::VFX},
            {".vfxmodule", AssetKind::VFX},
            {".vfxfield", AssetKind::VFX},
        };
        const auto found = kinds.find(extension);
        return found == kinds.end() ? AssetKind::Other : found->second;
    }

    const char* KindName(AssetKind kind)
    {
        switch (kind)
        {
            case AssetKind::Folder:
                return "Folder";
            case AssetKind::Model:
                return "Model";
            case AssetKind::Texture:
                return "Texture";
            case AssetKind::Material:
                return "Material";
            case AssetKind::Shader:
                return "Shader";
            case AssetKind::Scene:
                return "Scene";
            case AssetKind::Audio:
                return "Audio";
            case AssetKind::RetargetProfile:
                return "Retarget Profile";
            case AssetKind::AnimationClip:
                return "Animation Clip";
            case AssetKind::VolumeProfile:
                return "Volume Profile";
            case AssetKind::AudioAttenuation:
                return "Audio Attenuation";
            case AssetKind::AudioEvent:
                return "Audio Event";
            case AssetKind::AudioHRTF:
                return "Audio HRTF";
            case AssetKind::MusicSet:
                return "Music Set";
            case AssetKind::VFX:
                return "VFX";
            case AssetKind::Font:
                return "Font";
            case AssetKind::Prefab:
                return "Prefab";
            case AssetKind::StringTable:
                return "String Table";
            case AssetKind::UIStyle:
                return "UI Style";
            case AssetKind::UI:
                return "UI";
            case AssetKind::Timeline:
                return "Timeline";
            case AssetKind::Action:
                return "Action";
            case AssetKind::Expression:
                return "Expression";
            case AssetKind::PhysicsMaterial:
                return "Physics Material";
            case AssetKind::Cloth:
                return "Cloth";
            case AssetKind::Ragdoll:
                return "Ragdoll";
            case AssetKind::Video:
                return "Video";
            default:
                return "File";
        }
    }

    bool IsAssetSidecar(const fs::path& path)
    {
        const auto name = Lowercase(path.filename().u8string());
        const std::string sidecar = ".kmeta";
        return (name.size() >= sidecar.size() && name.compare(name.size() - sidecar.size(), sidecar.size(), sidecar) == 0) ||
               name.find(".kmeta.tmp-") != std::string::npos;
    }

    bool IsHidden(const fs::path& path)
    {
        const auto name = path.filename();
        return name.empty() || name.native().front() == '.' || IsAssetSidecar(name);
    }

    namespace
    {
        bool SameEntries(const std::vector<Entry>& a, const std::vector<Entry>& b)
        {
            return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const Entry& x, const Entry& y) {
                return x.Path == y.Path && x.Directory == y.Directory && x.Size == y.Size && x.Modified == y.Modified;
            });
        }

        std::vector<Entry> ReadDirectory(const fs::path& directory)
        {
            std::vector<Entry> entries;
            std::error_code    error;
            for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
            {
                const auto& item = *it;
                if (IsHidden(item.path()))
                    continue;
                Entry entry;
                entry.Path      = item.path();
                entry.Name      = item.path().filename().u8string();
                std::error_code ignored;
                entry.Directory = item.is_directory(ignored);
                entry.Extension = entry.Directory ? std::string() : Lowercase(item.path().extension().u8string());
                entry.Kind      = KindOf(item.path(), entry.Directory);
                entry.Size      = entry.Directory ? 0 : item.file_size(ignored);
                entry.Modified  = item.last_write_time(ignored);
                entries.push_back(std::move(entry));
            }
            SortEntries(entries, SortKey::Name, true);
            return entries;
        }
    } // namespace

    const std::vector<Entry>& DirectoryCache::List(const fs::path& directory)
    {
        const auto now    = std::chrono::steady_clock::now();
        auto [it, added]  = m_Listings.try_emplace(directory);
        auto& listing     = it->second;
        if (!added && now - listing.Checked < m_Interval)
            return listing.Entries;
        std::error_code error;
        const auto      writeTime = fs::last_write_time(directory, error);
        // A directory's write time covers added, removed and renamed entries; file
        // edits do not change it, so listings are re-read every few checks anyway.
        const bool stale = added || error || writeTime != listing.WriteTime || now - listing.Checked > m_Interval * 4;
        listing.Checked  = now;
        if (!stale)
            return listing.Entries;
        listing.WriteTime = writeTime;
        auto entries      = ReadDirectory(directory);
        if (added || !SameEntries(entries, listing.Entries))
        {
            listing.Entries = std::move(entries);
            ++m_Generation;
        }
        return listing.Entries;
    }

    bool DirectoryCache::HasSubdirectories(const fs::path& directory)
    {
        const auto& entries = List(directory);
        return std::any_of(entries.begin(), entries.end(), [](const Entry& entry) { return entry.Directory; });
    }

    void DirectoryCache::Invalidate()
    {
        m_Listings.clear();
        ++m_Generation;
    }

    void SortEntries(std::vector<Entry>& entries, SortKey key, bool ascending)
    {
        std::stable_sort(entries.begin(), entries.end(), [&](const Entry& a, const Entry& b) {
            if (a.Directory != b.Directory)
                return a.Directory;
            const auto nameA = Lowercase(a.Name), nameB = Lowercase(b.Name);
            bool       less = false, greater = false;
            switch (key)
            {
                case SortKey::Name:
                    less = nameA < nameB, greater = nameB < nameA;
                    break;
                case SortKey::Type:
                    less    = std::tie(a.Kind, a.Extension, nameA) < std::tie(b.Kind, b.Extension, nameB);
                    greater = std::tie(b.Kind, b.Extension, nameB) < std::tie(a.Kind, a.Extension, nameA);
                    break;
                case SortKey::Size:
                    less    = std::tie(a.Size, nameA) < std::tie(b.Size, nameB);
                    greater = std::tie(b.Size, nameB) < std::tie(a.Size, nameA);
                    break;
                case SortKey::Modified:
                    less    = std::tie(a.Modified, nameA) < std::tie(b.Modified, nameB);
                    greater = std::tie(b.Modified, nameB) < std::tie(a.Modified, nameA);
                    break;
            }
            return ascending ? less : greater;
        });
    }

    bool Filter::Matches(const Entry& entry) const
    {
        if (Narrowed && entry.Kind != AssetKind::Folder && !Kinds[static_cast<int>(entry.Kind)])
            return false;
        return Text.empty() || Lowercase(entry.Name).find(Lowercase(Text)) != std::string::npos;
    }

    bool Filter::IsActive() const
    {
        return !Text.empty() || Narrowed;
    }

    bool Filter::ShowsAllTypes() const
    {
        return !Narrowed;
    }

    void Filter::TogglePill(AssetKind kind)
    {
        const int index = int(kind);
        if (index <= 0 || index >= AssetKindCount)
            return;
        if (!Narrowed)
        {
            std::fill(std::begin(Kinds) + 1, std::end(Kinds), false);
            Kinds[index] = true;
            Narrowed     = true;
        }
        else
            Kinds[index] = !Kinds[index];
        if (std::none_of(std::begin(Kinds) + 1, std::end(Kinds), [](bool on) { return on; }))
            ShowAllTypes();
        Kinds[0] = true;
    }

    bool Filter::IsTypeSelected(AssetKind kind) const
    {
        const int index = int(kind);
        return index > 0 && index < AssetKindCount && Narrowed && Kinds[index];
    }

    std::vector<AssetKind> Filter::SelectedTypes() const
    {
        std::vector<AssetKind> selected;
        for (int i = 1; i < AssetKindCount; ++i)
            if (IsTypeSelected(AssetKind(i)))
                selected.push_back(AssetKind(i));
        return selected;
    }

    void Filter::ShowAllTypes()
    {
        std::fill(std::begin(Kinds), std::end(Kinds), true);
        Narrowed = false;
    }

    void Filter::SelectAllTypes()
    {
        std::fill(std::begin(Kinds), std::end(Kinds), true);
        Narrowed = true;
    }

    ChipRow LayoutChipRow(const std::vector<float>& widths, float available, float spacing,
                          const std::function<float(int)>& overflowWidth)
    {
        ChipRow row;
        const int count = int(widths.size());
        float     all   = 0.0f;
        for (float width : widths)
            all += spacing + width;
        if (all <= available)
        {
            row.Visible = count;
            row.Width   = all;
            return row;
        }
        // The most leading chips that leave room for "+N" with the rest.
        float used = 0.0f;
        for (int shown = 0; shown <= count; ++shown)
        {
            if (shown > 0)
                used += spacing + widths[shown - 1];
            if (used > available)
                break;
            const float total = used + spacing + overflowWidth(count - shown);
            if (total <= available)
            {
                row.Visible      = shown;
                row.Overflow     = count - shown;
                row.OverflowChip = true;
                row.Width        = total;
            }
        }
        if (!row.OverflowChip)
            row.Overflow = count; // Not even "+N" fits: nothing is drawn.
        return row;
    }

    fs::path UniqueChildPath(const fs::path& directory, const std::string& stem, const std::string& extension)
    {
        std::error_code error;
        if (!fs::is_directory(directory, error))
            return {};
        for (int index = 0; index < 10000; ++index)
        {
            const auto name = fs::u8path(stem + (index ? " (" + std::to_string(index) + ")" : std::string()) + extension);
            if (name.native().size() > 255)
                return {};
            const auto candidate = directory / name;
            if (!fs::exists(candidate, error))
                return error ? fs::path() : candidate;
        }
        return {};
    }

    bool ValidName(const std::string& name)
    {
        if (name.empty() || name.size() > 255 || name == "." || name == ".." || name.back() == '.' ||
            name.back() == ' ' || name.front() == ' ')
            return false;
        return std::none_of(name.begin(), name.end(), [](unsigned char c) {
            return c < 32 || c == 127 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' ||
                   c == '<' || c == '>' || c == '|';
        });
    }

    bool IsWithin(const fs::path& path, const fs::path& ancestor)
    {
        auto a = ancestor.begin();
        auto p = path.begin();
        for (; a != ancestor.end(); ++a, ++p)
        {
            if (a->empty())
                continue;
            if (p == path.end() || *a != *p)
                return false;
        }
        return true;
    }

    std::optional<fs::path> FollowMove(const fs::path& file, const fs::path& from, const fs::path& to)
    {
        std::error_code error;
        const auto      old = fs::weakly_canonical(from, error), path = fs::weakly_canonical(file, error);
        if (file.empty() || !IsWithin(path, old))
            return std::nullopt;
        const auto rest = path.lexically_relative(old);
        return rest == fs::path(".") ? to : to / rest;
    }

    void Selection::Click(const fs::path& item, bool ctrl, bool shift, const std::vector<fs::path>& order)
    {
        if (shift && !m_Anchor.empty())
        {
            const auto from = std::find(order.begin(), order.end(), m_Anchor);
            const auto to   = std::find(order.begin(), order.end(), item);
            if (from != order.end() && to != order.end())
            {
                if (!ctrl)
                    m_Items.clear();
                const auto [first, last] = std::minmax(from, to);
                m_Items.insert(first, last + 1);
                return;
            }
        }
        if (ctrl)
        {
            if (!m_Items.erase(item))
                m_Items.insert(item);
            m_Anchor = item;
            return;
        }
        Set(item);
    }

    void Selection::Set(const fs::path& item)
    {
        m_Items  = {item};
        m_Anchor = item;
    }

    void Selection::SetAll(const std::vector<fs::path>& items)
    {
        m_Items = std::set<fs::path>(items.begin(), items.end());
        if (!items.empty() && !m_Items.count(m_Anchor))
            m_Anchor = items.front();
    }

    void Selection::Clear()
    {
        m_Items.clear();
        m_Anchor.clear();
    }

    void Selection::Retain(const std::vector<fs::path>& present)
    {
        const std::set<fs::path> keep(present.begin(), present.end());
        for (auto it = m_Items.begin(); it != m_Items.end();)
            it = keep.count(*it) ? std::next(it) : m_Items.erase(it);
        if (!keep.count(m_Anchor))
            m_Anchor.clear();
    }

    std::vector<fs::path> Selection::Ordered(const std::vector<fs::path>& order) const
    {
        std::vector<fs::path> result;
        for (const auto& item : order)
            if (m_Items.count(item))
                result.push_back(item);
        // Selected items that are not displayed (e.g. filtered out) keep their order last.
        for (const auto& item : m_Items)
            if (std::find(order.begin(), order.end(), item) == order.end())
                result.push_back(item);
        return result;
    }
} // namespace Kans::Browser
