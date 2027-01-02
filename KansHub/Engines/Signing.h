#pragma once
#include <string>

namespace Kans::Hub
{
    // P-256, fixed width big-endian x || y and r || s. Pin the owner's public
    // output from KansHubKey here before publishing the first catalog.
    inline constexpr char ReleaseKey[] = "bddeac9bf3481b9a6f2b5c5cf10bed7d84cf017ffe3e1153b06bddc073ebfc5a"
                                         "e366db95f7889ff8a906e837927278aac1206e81e3b03007577c97562d6353bd";
    std::string           GenerateKey();
    std::string           Sign(const std::string& privateKey, const std::string& bytes);
    void                  Verify(const std::string& publicKey, const std::string& bytes, const std::string& signature);
} // namespace Kans::Hub
