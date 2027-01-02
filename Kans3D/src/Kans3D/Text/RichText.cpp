#include "kspch.h"
#include "RichText.h"
#include <charconv>
#include "Kans3D/UI/StringTable.h"

namespace Kans
{
    std::optional<RichText> ParseRichText(const std::string& source)
    {
        if (source.size() > 65536)
            return {};
        RichText                                      result;
        RichSpan                                      active;
        std::vector<std::pair<std::string, RichSpan>> stack;
        uint32_t                                      icons = 0, links = 0;
        auto                                          append = [&](std::string_view s, size_t offset) {
            if (result.Spans.empty() || !active.Icon.empty() || [&] {
                    const auto& last = result.Spans.back();
                    return !last.Icon.empty() || active.Size != last.Size || active.Bold != last.Bold ||
                           active.LinkIndex != last.LinkIndex || active.Color != last.Color;
                }())
            {
                active.Begin = uint32_t(result.Text.size());
                result.Spans.push_back(active);
            }
            result.Text.append(s);
            result.SourceOffsets.insert(result.SourceOffsets.end(), s.size(), uint32_t(offset));
        };
        for (size_t i = 0; i < source.size();)
        {
            if (source[i] != '<')
            {
                if (source.compare(i, 4, "&lt;") == 0 || source.compare(i, 4, "&gt;") == 0)
                {
                    append(source[i + 1] == 'l' ? "<" : ">", i);
                    i += 4;
                }
                else if (source.compare(i, 5, "&amp;") == 0)
                {
                    append("&", i);
                    i += 5;
                }
                else
                {
                    append(std::string_view(source).substr(i, 1), i);
                    ++i;
                }
                continue;
            }
            auto end = source.find('>', i + 1);
            if (end == std::string::npos)
                return {};
            auto tag = source.substr(i + 1, end - i - 1);
            if (tag.empty())
                return {};
            if (tag.front() == '/')
            {
                if (stack.empty() || stack.back().first != tag.substr(1))
                    return {};
                active = std::move(stack.back().second);
                stack.pop_back();
            }
            else if (tag.rfind("icon=", 0) == 0 && tag.back() == '/')
            {
                active.Icon = tag.substr(5, tag.size() - 6);
                if (++icons > 256 || !ValidStringKey(active.Icon))
                    return {};
                append(u8"\uFFFC", i);
                active.Icon.clear();
            }
            else
            {
                if (stack.size() >= 32)
                    return {};
                auto split = tag.find('=');
                auto name  = tag.substr(0, split);
                auto value = split == std::string::npos ? std::string() : tag.substr(split + 1);
                stack.emplace_back(name, active);
                if (tag == "b")
                    active.Bold = true;
                else if (name == "link" && active.Link.empty() && ValidStringKey(value))
                {
                    active.Link      = value;
                    active.LinkIndex = ++links;
                }
                else if (name == "size")
                {
                    auto last   = value.data() + value.size();
                    auto parsed = std::from_chars(value.data(), last, active.Size);
                    if (parsed.ec != std::errc {} || parsed.ptr != last || active.Size < 1 || active.Size > 500)
                        return {};
                }
                else if (name == "color" && (value.size() == 7 || value.size() == 9) && value.front() == '#')
                {
                    glm::vec4 color(1);
                    for (size_t j = 1; j < value.size(); j += 2)
                    {
                        unsigned channel = 0;
                        auto     first   = value.data() + j;
                        auto     parsed  = std::from_chars(first, first + 2, channel, 16);
                        if (parsed.ec != std::errc {} || parsed.ptr != first + 2)
                            return {};
                        color[int(j / 2)] = float(channel) / 255;
                    }
                    active.Color = color;
                }
                else
                    return {};
            }
            i = end + 1;
        }
        if (!stack.empty() || result.Spans.size() > 4096)
            return {};
        result.SourceOffsets.push_back(uint32_t(source.size()));
        return result;
    }
} // namespace Kans
