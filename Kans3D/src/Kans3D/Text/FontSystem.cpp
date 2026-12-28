#include "kspch.h"
#include "FontSystem.h"
#include <mutex>
#include <set>
#include <thread>
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Project/GamePackage.h"
#include "GlyphAtlas.h"
#include "ScopedFontSystem.h"
namespace Kans
{
    FontSystem::FontSystem(std::filesystem::path folder) :
        m_Folder(folder.empty() ? KansFileSystem::GetFontsFolder() : std::move(folder))
    {}
    namespace
    {
        const auto               ApplicationThread = std::this_thread::get_id();
        thread_local FontSystem* ActiveFonts = nullptr;
    }

    ScopedFontSystem::ScopedFontSystem(const std::filesystem::path& folder) :
        Instance(folder.empty() ? std::filesystem::path(".") : folder), Previous(ActiveFonts)
    {
        ActiveFonts = &Instance;
    }
    ScopedFontSystem::~ScopedFontSystem() { ActiveFonts = Previous; }

    FontSystem& FontSystem::Default()
    {
        if (ActiveFonts)
            return *ActiveFonts;
        static thread_local FontSystem system;
        return system;
    }
    std::string FontSystem::Region(const std::string& language)
    {
        std::string l = language;
        for (auto& c : l)
            if (c >= 'A' && c <= 'Z')
                c += 32;
        if (l == "ja" || l.rfind("ja-", 0) == 0)
            return "JP";
        if (l == "ko" || l.rfind("ko-", 0) == 0)
            return "KR";
        if (l.rfind("zh-hk", 0) == 0 || l.find("-hk") != std::string::npos)
            return "HK";
        if (l.rfind("zh-hans", 0) == 0 || l.rfind("zh-cn", 0) == 0 || l.rfind("zh-sg", 0) == 0)
            return "SC";
        return "TC";
    }
    using FontBytes = std::shared_ptr<const std::vector<std::byte>>;

    static std::variant<FontBytes, AssetError> ReadFontFile(const std::filesystem::path& file)
    {
        struct Entry
        {
            std::filesystem::path                       File;
            std::weak_ptr<const void>                   Package;
            std::weak_ptr<const std::vector<std::byte>> Bytes;
        };
        static std::mutex         mutex;
        static std::vector<Entry> cache;
        std::weak_ptr<const void> package;
#ifdef _WIN32
        const auto game = GamePackage::Active();
        package         = game;
#endif
        std::error_code error;
        const auto      path = std::filesystem::absolute(file, error);
        // Keep the lock through the cold read so simultaneous layouts only load each file once.
        std::lock_guard<std::mutex> lock(mutex);
        for (auto it = cache.begin(); it != cache.end();)
        {
            if (auto bytes = it->Bytes.lock())
            {
                if (!error && it->File == path && !package.owner_before(it->Package) &&
                    !it->Package.owner_before(package))
                    return bytes;
                ++it;
            }
            else
                it = cache.erase(it);
        }
        auto read = [&]() -> std::variant<std::vector<std::byte>, AssetError> {
#ifdef _WIN32
            if (game)
            {
                try
                {
                    return game->Reader.Read(
                        "Engine/Fonts/" + file.lexically_relative(KansFileSystem::GetFontsFolder()).generic_u8string(),
                        PackageKind::Font);
                }
                catch (const std::exception& exception)
                {
                    return AssetError {AssetErrorCode::InvalidData, exception.what()};
                }
            }
#endif
            return ReadProductFile(file, 128 * 1024 * 1024);
        };
        auto result = read();
        if (auto* failure = std::get_if<AssetError>(&result))
            return *failure;
        auto bytes = std::make_shared<const std::vector<std::byte>>(std::get<std::vector<std::byte>>(std::move(result)));
        if (!error)
            cache.push_back({path, package, bytes});
        return bytes;
    }
    Ref<const FontAsset> FontSystem::Load(const std::filesystem::path& file, uint32_t face)
    {
        auto bytes = ReadFontFile(file);
        if (auto* e = std::get_if<AssetError>(&bytes))
        {
            if (Log::GetCoreLogger())
                CORE_ERROR("{}", e->Message);
            return {};
        }
        FontSettings s;
        s.Face    = face;
        s.Preload = "none";
        auto data = ReadFontData(std::get<FontBytes>(bytes), s);
        if (!std::holds_alternative<FontData>(data))
            return {};
        auto font = CreateRef<FontAsset>(std::get<FontData>(std::move(data)));
        m_Tracked.push_back(font);
        font->Atlas().BeginFrame(m_Frame);
        return font;
    }
    Ref<const FontAsset> FontSystem::Latin()
    {
        if (!m_Latin)
            m_Latin = Load(m_Folder / "Roboto/Roboto-Regular.ttf");
        return m_Latin;
    }
    Ref<const FontAsset> FontSystem::CJK(const std::string& language)
    {
        auto region = Region(language);
        auto found  = m_CJK.find(region);
        if (found != m_CJK.end())
            return found->second;
        if (!m_CJKBytes)
        {
            auto read = ReadFontFile(m_Folder / "NotoSansCJK/NotoSansCJK-Regular.ttc");
            if (!std::holds_alternative<FontBytes>(read))
                return {};
            m_CJKBytes = std::get<FontBytes>(std::move(read));
        }
        auto*    blob     = hb_blob_create(reinterpret_cast<const char*>(m_CJKBytes->data()),
                                           unsigned(m_CJKBytes->size()),
                                           HB_MEMORY_MODE_READONLY,
                                           nullptr,
                                           nullptr);
        auto     count    = hb_face_count(blob);
        uint32_t selected = count;
        for (uint32_t i = 0; i < count; ++i)
        {
            auto* face   = hb_face_create(blob, i);
            auto  family = FontName(face, 1);
            hb_face_destroy(face);
            if (family == "Noto Sans CJK " + region)
            {
                selected = i;
                break;
            }
        }
        hb_blob_destroy(blob);
        if (selected == count)
            return {};
        FontSettings s;
        s.Face    = selected;
        s.Preload = "none";
        auto data = ReadFontData(m_CJKBytes, s);
        if (!std::holds_alternative<FontData>(data))
            return {};
        auto font     = CreateRef<FontAsset>(std::get<FontData>(std::move(data)));
        m_CJK[region] = font;
        m_Tracked.push_back(font);
        font->Atlas().BeginFrame(m_Frame);
        return font;
    }
    std::vector<Ref<const FontAsset>> FontSystem::Chain(const Ref<const FontAsset>& primary,
                                                        const std::string&          language,
                                                        Fallbacks*                  fallbacks,
                                                        const Resolver&             lookup)
    {
        std::vector<Ref<const FontAsset>>         chain;
        std::set<const FontAsset*>                seen;
        std::set<AssetID>                         ids;
        std::function<void(Ref<const FontAsset>)> add = [&](Ref<const FontAsset> f) {
            if (!f || !seen.insert(f.get()).second || chain.size() >= 64)
                return;
            chain.push_back(f);
            for (auto id : f->GetData().Settings.Fallbacks)
                if (ids.insert(id).second)
                {
                    auto resolved = Resolve(id, lookup);
                    if (fallbacks)
                        fallbacks->emplace_back(id, resolved);
                    add(std::move(resolved));
                }
        };
        add(primary);
        // AssetManager shares project fonts, including fallbacks. Only the application thread
        // uses their mutable atlases. Worker copies share the immutable font file bytes.
        if (!chain.empty() && std::this_thread::get_id() != ApplicationThread)
        {
            using WeakFont = WeakRef<const FontAsset>;
            static thread_local std::map<WeakFont, WeakFont, std::owner_less<WeakFont>> copies;
            for (auto it = copies.begin(); it != copies.end();)
                if (it->first.expired() || it->second.expired())
                    it = copies.erase(it);
                else
                    ++it;
            for (auto& font : chain)
            {
                if (font == m_Latin)
                    continue;
                auto& copy  = copies[font];
                auto  local = copy.lock();
                if (!local)
                    copy = local = CreateRef<FontAsset>(font->GetData());
                font = std::move(local);
            }
        }
        add(Latin());
        add(CJK(language));
        for (const auto& f : chain)
        {
            f->Atlas().BeginFrame(m_Frame);
            bool tracked = false;
            for (const auto& w : m_Tracked)
                if (w.lock() == f)
                {
                    tracked = true;
                    break;
                }
            if (!tracked)
                m_Tracked.push_back(f);
        }
        return chain;
    }
    void FontSystem::BeginFrame(uint64_t frame)
    {
        m_Frame = std::max(frame, m_Frame);
        for (auto i = m_Tracked.begin(); i != m_Tracked.end();)
            if (auto f = i->lock())
            {
                f->Atlas().BeginFrame(m_Frame);
                ++i;
            }
            else
                i = m_Tracked.erase(i);
    }
    size_t FontSystem::Rasterize(size_t budget)
    {
        size_t n = 0;
        for (auto& w : m_Tracked)
            if (auto f = w.lock())
            {
                auto attempts = std::min(budget, f->Atlas().PendingCount());
                auto count    = f->Atlas().Rasterize(attempts);
                n += count;
                budget -= attempts;
                if (!budget)
                    break;
            }
        return n;
    }
} // namespace Kans
