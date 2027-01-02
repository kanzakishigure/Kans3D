#pragma once
#include <cctype>
#include <string_view>
namespace Kans
{
    inline bool NaturalLess(std::string_view a, std::string_view b)
    {
        while (!a.empty() && !b.empty())
        {
            // Large choice lists share long folder prefixes. Scan a number only at the
            // start of a numeric run, and avoid case conversion for identical bytes.
            if (a.front() >= '0' && a.front() <= '9' && b.front() >= '0' && b.front() <= '9')
            {
                const auto x = a.find_first_not_of("0123456789"), y = b.find_first_not_of("0123456789");
                auto left = a.substr(0, x), right = b.substr(0, y);
                a.remove_prefix(left.size());
                b.remove_prefix(right.size());
                while (!left.empty() && left.front() == '0')
                    left.remove_prefix(1);
                while (!right.empty() && right.front() == '0')
                    right.remove_prefix(1);
                if (left.size() != right.size())
                    return left.size() < right.size();
                if (left != right)
                    return left < right;
                continue;
            }
            if (a.front() != b.front())
            {
                const int l = std::tolower((unsigned char)a.front()), r = std::tolower((unsigned char)b.front());
                if (l != r)
                    return l < r;
            }
            a.remove_prefix(1);
            b.remove_prefix(1);
        }
        return a.empty() && !b.empty();
    }

} // namespace Kans
