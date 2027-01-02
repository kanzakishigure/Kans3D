#pragma once
#include "Engines/Hub.h"
namespace Kans::Hub::Setup
{
    fs::path TestRoot();
    fs::path Uninstaller(const Json& row);
    bool     OtherAssociation();
    void     ClearUnusedPackage(const Json& row, const Json& state);
    void     Register(const std::string& id, const Json& old, const Json& next, bool restoring = false);
} // namespace Kans::Hub::Setup
