#include "kspch.h"
#include <mutex>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Core/Log/Log.h"
#include "StringTable.h"
#include "UIInstance.h"

namespace Kans
{
    namespace
    {
        std::string                                    GameLocale;
        std::mutex                                     DraftMutex;
        std::map<AssetID, Ref<const StringTableAsset>> Drafts;
    } // namespace
    void PublishStringTableEdit(AssetID id, Ref<const StringTableAsset> table)
    {
        std::lock_guard<std::mutex> guard(DraftMutex);
        if (table)
            Drafts[id] = std::move(table);
        else
            Drafts.erase(id);
    }
    Ref<const StringTableAsset> EditedStringTable(AssetID id)
    {
        std::lock_guard<std::mutex> guard(DraftMutex);
        auto                        it = Drafts.find(id);
        return it != Drafts.end() ? it->second : nullptr;
    }
    const std::string& UILocale() { return GameLocale; }
    bool               SetUILocale(std::string locale)
    {
        if (!locale.empty())
        {
            locale = CanonicalLocale(std::move(locale));
            if (locale.empty())
                return false;
        }
        GameLocale = std::move(locale);
        return true;
    }
    TextLayoutRequest UIRuntimeWidget::TextRequest(glm::vec2 size, float scale) const
    {
        auto request = UITextRequest(Data, size, scale);
        if (Label)
        {
            request.Rich       = Label->Rich ? &*Label->Rich : nullptr;
            request.PixelScale = scale;
            request.Text       = request.Rich ? request.Rich->Text : Label->Text;
            if (request.Language.empty())
                request.Language = Label->Language;
        }
        return request;
    }
    void UIInstance::SetPreviewLocale(std::string locale)
    {
        m_PreviewLocale = CanonicalLocale(std::move(locale));
        ResolveLabels(false);
    }
    void UIInstance::SetTableAssets(AssetManager* assets)
    {
        m_TableAssets = assets;
        if (!m_Tables.empty())
            ResolveLabels(false);
    }
    std::string UIInstance::Translate(const UIRuntimeWidget& w, const std::string& key, std::string fallback) const
    {
        if (!key.empty())
        {
            auto table = m_Tables.find(w.TableID);
            if (table != m_Tables.end() && table->second)
                if (auto cell = table->second->Data.Lookup(key, m_LastLocale))
                    return cell->second;
            if (fallback.empty())
                return key;
        }
        return fallback;
    }
    void UIInstance::ResolveLabels(bool rebuild, UIRuntimeWidget* target, bool subtree)
    {
        const auto& locale = m_PreviewLocale ? *m_PreviewLocale : UILocale();
        auto        load   = [&](AssetID id) -> Ref<const StringTableAsset> {
            if (!m_TableAssets || !id.IsValid())
                return {};
            if (auto draft = EditedStringTable(id))
                return draft;
            auto result = m_TableAssets->Request<StringTableAsset>(id);
            if (result.State == AssetLoadState::Loading)
            {
                auto previous = m_Tables.find(id);
                return previous == m_Tables.end() ? nullptr : previous->second;
            }
            if (result.State == AssetLoadState::Failed && m_MissingKeys.emplace(id, "").second && Log::GetCoreLogger())
                CORE_WARN("Cannot load UI string table {}", id.ToString());
            return result.IsReady() ? result.Asset : nullptr;
        };
        if (!rebuild)
        {
            bool changed = m_LastLocale != locale;
            for (auto& [id, old] : m_Tables)
            {
                auto current = load(id);
                if (old != current)
                {
                    old     = current;
                    changed = true;
                    for (auto it = m_MissingKeys.lower_bound({id, ""}); it != m_MissingKeys.end() && it->first == id;)
                        it = m_MissingKeys.erase(it);
                }
            }
            if (!changed)
                return;
        }
        else if (!target)
            m_Tables.clear();
        m_LastLocale = locale;
        auto resolve = [&](auto&& self, UIRuntimeWidget* nodes, size_t count, AssetID parent) -> bool {
            bool dirty = false;
            for (size_t j = 0; j < count; ++j)
            {
                auto& w  = nodes[j];
                auto id = AssetID::FromString(UIProperty<std::string>(w.Data, "StringTable", ""));
                if (!id.IsValid())
                    id = parent;
                if (w.List && (!rebuild || w.TableID != id))
                    w.List->First = -1;
                w.TableID = id;
                if (id.IsValid() && !m_Tables.count(id))
                    m_Tables.emplace(id, load(id));
                if (subtree && self(self, w.Children.data(), w.Children.size(), id))
                {
                    w.MeasureDirty = true;
                    if (UIProperty<std::string>(w.Data, "Layout", "None") != "None" ||
                        UIProperty<bool>(w.Data, "FitHeight", false) || UIProperty<bool>(w.Data, "FitWidth", false))
                        w.GroupDirty = w.RectDirty = true;
                    dirty = true;
                }
                if (w.Data.Type != UIWidgetType::Text)
                    continue;
                auto       key  = UIProperty<std::string>(w.Data, "TextKey", "");
                const bool rich = UIProperty<bool>(w.Data, "RichText", false);
                if (key.empty() && !rich)
                {
                    if (!w.Label)
                        continue;
                    w.Label.reset();
                }
                else
                {
                    auto next  = std::make_shared<UILabel>();
                    next->Text = UIProperty<std::string>(w.Data, "Text", "");
                    if (!key.empty())
                    {
                        auto [it, inserted] = m_Tables.try_emplace(id);
                        if (inserted)
                            it->second = load(id);
                        const auto& table = it->second;
                        if (auto cell = table ? table->Data.Lookup(key, locale) : nullptr)
                        {
                            next->Language = cell->first;
                            next->Text     = cell->second;
                        }
                        else
                        {
                            if (next->Text.empty())
                                next->Text = key;
                            if ((table || !id.IsValid()) && m_MissingKeys.emplace(id, key).second &&
                                Log::GetCoreLogger())
                                CORE_WARN("Missing UI text key '{}' in table {}", key, id.ToString());
                        }
                    }
                    if (w.Label && w.Label->Language == next->Language && w.Label->Text == next->Text &&
                        (!rebuild || w.Label->Rich.has_value() == rich))
                        continue;
                    if (rich)
                    {
                        next->Rich = ParseRichText(next->Text);
                        if (!next->Rich &&
                            m_MissingKeys.emplace(id, "<" + w.Key + ">" + key + ":" + next->Language).second &&
                            Log::GetCoreLogger())
                            CORE_WARN("Invalid rich text in widget '{}', key '{}'", w.Path, key);
                    }
                    w.Label = std::move(next);
                }
                w.MeasureDirty = w.LayoutDirty = w.RectDirty = true;
                dirty                                        = true;
            }
            return dirty;
        };
        auto root = AssetID::FromString(UIProperty<std::string>(m_CanvasRoot.Data, "StringTable", ""));
        if (target)
        {
            if (!subtree)
                root = target->TableID;
            else if (auto slash = target->Path.rfind('/'); slash != std::string::npos)
                if (auto parent = Find(target->Path.substr(0, slash)))
                    root = parent->TableID;
        }
        if (resolve(resolve, target ? target : m_Widgets.data(), target ? 1 : m_Widgets.size(), root))
            ++m_RenderRevision;
    }
} // namespace Kans
