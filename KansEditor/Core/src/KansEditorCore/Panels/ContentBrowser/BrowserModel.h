#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <optional>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

// Content browser state without UI: directory listings, sorting, filtering and
// selection.
namespace Kans::Browser
{
    namespace fs = std::filesystem;

    enum class AssetKind
    {
        Folder,
        Model,
        Texture,
        Material,
        Shader,
        Scene,
        Audio,
        Font,
        UI,
        UIStyle,
        Timeline,
        Action,
        Expression,
        PhysicsMaterial,
        Cloth,
        Ragdoll,
        Video,
        AudioEvent,
        RetargetProfile,
        AnimationClip,
        VolumeProfile,
        AudioAttenuation,
        AudioHRTF,
        MusicSet,
        VFX,
        StringTable,
        Prefab,
        Other,
    };
    constexpr int AssetKindCount = int(AssetKind::Other) + 1;

    [[nodiscard]] KANS_EDITOR_API AssetKind   KindOf(const fs::path& path, bool directory);
    [[nodiscard]] KANS_EDITOR_API const char* KindName(AssetKind kind);
    [[nodiscard]] KANS_EDITOR_API std::string Lowercase(std::string text);

    struct Entry
    {
        fs::path            Path; // Absolute.
        std::string         Name; // UTF-8 file name.
        std::string         Extension; // Lowercase, with the dot.
        bool                Directory = false;
        AssetKind           Kind      = AssetKind::Other;
        uint64_t            Size      = 0;
        fs::file_time_type  Modified {};
    };

    [[nodiscard]] bool IsAssetSidecar(const fs::path& path);
    // Files the browser never shows: asset sidecars and their temporaries, and
    // hidden dot files.
    [[nodiscard]] bool IsHidden(const fs::path& path);

    // Lists directories on demand and re-reads a listing when the directory
    // changes on disk (checked at most every `interval`) or after Invalidate().
    class DirectoryCache
    {
    public:
        explicit DirectoryCache(std::chrono::milliseconds interval = std::chrono::milliseconds(500)) :
            m_Interval(interval)
        {
        }

        // Folders first, then files, each by name.
        KANS_EDITOR_API const std::vector<Entry>& List(const fs::path& directory);
        KANS_EDITOR_API bool                      HasSubdirectories(const fs::path& directory);
        KANS_EDITOR_API void                      Invalidate();
        // Changes when any listing is re-read; lets callers refresh derived data.
        uint64_t Generation() const { return m_Generation; }

    private:
        struct Listing
        {
            fs::file_time_type                    WriteTime {};
            std::chrono::steady_clock::time_point Checked {};
            std::vector<Entry>                    Entries;
        };
        std::chrono::milliseconds   m_Interval;
        std::map<fs::path, Listing> m_Listings;
        uint64_t                    m_Generation = 0;
    };

    enum class SortKey
    {
        Name,
        Type,
        Size,
        Modified,
    };

    // Folders always come first.
    KANS_EDITOR_API void SortEntries(std::vector<Entry>& entries, SortKey key, bool ascending);

    struct Filter
    {
        static_assert(AssetKindCount == 28, "Every kind starts shown: extend Kinds below.");
        std::string Text; // Case-insensitive substring of the name.
        bool        Kinds[AssetKindCount] = {true, true, true, true, true, true, true, true, true, true, true,
                                             true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true};

        // False: no type filter, every type is shown and nothing is checked. True: only the
        // checked types are shown (Select all checks every type, so unchecking one excludes it).
        bool        Narrowed = false;

        KANS_EDITOR_API bool Matches(const Entry& entry) const;
        KANS_EDITOR_API bool IsActive() const;
        // Type pills. Without a type filter, clicking one shows only that type; otherwise a
        // click toggles it, and turning the last one off removes the type filter. Folders are
        // always shown.
        KANS_EDITOR_API void TogglePill(AssetKind kind);
        KANS_EDITOR_API bool ShowsAllTypes() const;
        // The Filters dropdown checks the types the browser is narrowed to; none while every
        // type is shown. Its checkboxes and the chips' x toggle through TogglePill.
        KANS_EDITOR_API bool IsTypeSelected(AssetKind kind) const;
        // The chips beside the Filters button, in kind order; empty while every type is shown.
        KANS_EDITOR_API std::vector<AssetKind> SelectedTypes() const;
        // The dropdown's "Clear" and the reset button: no type filter, so every type is shown.
        KANS_EDITOR_API void ShowAllTypes();
        // The dropdown's "Select all": every type checked, so unchecking one excludes just it.
        KANS_EDITOR_API void SelectAllTypes();
    };

    // The chips after the Filters button, in one row of `available` width: every chip when
    // they all fit, otherwise as many as fit followed by a "+N" chip for the rest (its width
    // from `overflowWidth(N)`). Each chip, the "+N" one too, is preceded by `spacing`.
    struct ChipRow
    {
        int   Visible  = 0; // The first `Visible` chips are drawn.
        int   Overflow = 0; // Chips behind "+N"; 0 when every chip is drawn.
        bool  OverflowChip = false; // Whether "+N" is drawn (false only when not even it fits).
        float Width    = 0.0f; // Width used, spacing included; never more than `available`.
    };
    [[nodiscard]] KANS_EDITOR_API ChipRow LayoutChipRow(const std::vector<float>&        widths,
                                                        float                            available,
                                                        float                            spacing,
                                                        const std::function<float(int)>& overflowWidth);

    // A path in `directory` that does not exist yet: "name.ext", "name (1).ext", ...
    [[nodiscard]] fs::path UniqueChildPath(const fs::path& directory, const std::string& stem, const std::string& extension);
    // A file or folder name without separators, reserved names or control characters.
    [[nodiscard]] KANS_EDITOR_API bool ValidName(const std::string& name);
    // True when `path` is `ancestor` or inside it.
    [[nodiscard]] KANS_EDITOR_API bool IsWithin(const fs::path& path, const fs::path& ancestor);
    // Where a file is after `from`, itself or a folder above it, was renamed or moved to `to`; none when it stays.
    [[nodiscard]] KANS_EDITOR_API std::optional<fs::path>
                                  FollowMove(const fs::path& file, const fs::path& from, const fs::path& to);

    // Multi-selection with a range anchor, in the order items are displayed.
    class Selection
    {
    public:
        // Plain click selects one item, Ctrl toggles, Shift selects the range from
        // the anchor in `order`.
        KANS_EDITOR_API void Click(const fs::path& item, bool ctrl, bool shift, const std::vector<fs::path>& order);
        KANS_EDITOR_API void Set(const fs::path& item);
        KANS_EDITOR_API void SetAll(const std::vector<fs::path>& items);
        KANS_EDITOR_API void Clear();
        // Drops items that are no longer present.
        KANS_EDITOR_API void Retain(const std::vector<fs::path>& present);

        bool                      Contains(const fs::path& item) const { return m_Items.count(item) != 0; }
        bool                      Empty() const { return m_Items.empty(); }
        size_t                    Size() const { return m_Items.size(); }
        const fs::path&           Anchor() const { return m_Anchor; }
        // Selected items in `order` order.
        KANS_EDITOR_API std::vector<fs::path> Ordered(const std::vector<fs::path>& order) const;
        const std::set<fs::path>& Items() const { return m_Items; }

    private:
        std::set<fs::path> m_Items;
        fs::path           m_Anchor;
    };
} // namespace Kans::Browser
