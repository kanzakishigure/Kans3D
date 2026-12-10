#include "PathResolution.h"
#include <algorithm>

namespace Kans
{
    namespace fs = std::filesystem;

    fs::path ResolvePath(const fs::path& path, std::error_code& error)
    {
        const auto resolve = [&](const fs::path& input) {
            const auto absolute = fs::absolute(input, error);
            return error ? fs::path {} : fs::weakly_canonical(absolute, error);
        };

#ifdef _WIN32
        // Win32 normalizes parent components before opening paths. Resolve each
        // prefix first so '..' refers to the parent of the link's target.
        if (std::find(path.begin(), path.end(), "..") != path.end())
        {
            auto prefix = path.root_path();
            for (const auto& component : path.relative_path())
            {
                if (component.empty() || component == ".")
                    continue;
                if (component == "..")
                {
                    prefix = resolve(prefix.empty() ? fs::path(".") : prefix);
                    if (error)
                        return {};
                    // Let Win32 clamp traversal at drive and UNC share roots.
                    prefix = fs::absolute(prefix / "..", error);
                    if (error)
                        return {};
                }
                else
                {
                    // Append a component even if it is the drive in a device path.
                    if (prefix.has_filename())
                        prefix += fs::path::preferred_separator;
                    prefix += component;
                }
            }
            return resolve(prefix);
        }
#endif
        return resolve(path);
    }

    fs::path ResolvePath(const fs::path& path)
    {
        std::error_code error;
        auto            resolved = ResolvePath(path, error);
        if (error)
            throw fs::filesystem_error("Could not resolve path", path, error);
        return resolved;
    }

    fs::path RelativePathWithin(const fs::path& path, const fs::path& root)
    {
        auto relative = path.lexically_relative(root);
        if (!relative.empty() && *relative.begin() != "..")
            return relative;

#ifdef _WIN32
        // A resolved path can still have a different spelling for the same
        // directory. Compare file identities without folding case-sensitive names.
        fs::path suffix;
        for (auto ancestor = path; !ancestor.empty();)
        {
            std::error_code error;
            if (fs::equivalent(ancestor, root, error))
                return suffix.empty() ? fs::path(".") : suffix;
            const auto parent = ancestor.parent_path();
            if (parent == ancestor)
                break;
            if (ancestor.has_filename())
                suffix = suffix.empty() ? ancestor.filename() : ancestor.filename() / suffix;
            ancestor = parent;
        }
#endif
        return {};
    }
} // namespace Kans
