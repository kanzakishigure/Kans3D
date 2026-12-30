#pragma once
#include <string>

namespace Kans::Hub
{
    // P-256, fixed width big-endian x || y and r || s. Pin the owner's public
    // output from KansHubKey here before publishing the first catalog.
    inline constexpr char ReleaseKey[] = "93cea1156f7cd33f165bc44d3576926537ca864284b28bcc43037c6c1ebc3420"
                                         "5348f68e8d4a97c37049c12587d7e46fc403e2119967253b3e986f6965b77d1e";
    std::string           GenerateKey();
    std::string           Sign(const std::string& privateKey, const std::string& bytes);
    void                  Verify(const std::string& publicKey, const std::string& bytes, const std::string& signature);
} // namespace Kans::Hub
