#include <iostream>
#include "Engines/Internal.h"
#include "Engines/Paths.h"
#include "Engines/Signing.h"
#ifndef _WIN32
#include <sys/stat.h>
#endif

using namespace Kans::Hub;

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    bool json = false;
    try
    {
        std::vector<fs::path> args;
        for (int i = 1; i < argc; ++i)
            if (fs::path(argv[i]) == "--json")
                json = true;
            else
                args.emplace_back(argv[i]);

        if (args.size() == 2 && (args[0] == "release" || args[0] == "verify-release" || args[0] == "verify-catalog"))
        {
            const auto file      = Absolute(args[1]);
            auto       signature = file;
            signature += ".sig";
            auto       bytes   = Read(file);
            auto       list    = Json::parse(bytes);
            const bool testing = list.at("release").get<std::string>().rfind("TEST", 0) == 0;
            if (args[0] == "verify-catalog")
            {
                Verify(testing ? list.at("testPublicKey").get<std::string>() : ReleaseKey, bytes, Read(signature));
                return 0;
            }
            if (args[0] == "verify-release")
            {
                if (list.at("release") != "RELEASE" || list.contains("testPublicKey"))
                    throw Error(Code::Invalid, "A test or dirty release cannot be uploaded.");
                Verify(ReleaseKey, bytes, Read(signature));
                return 0;
            }
            std::string secret;
            if (testing)
            {
                secret                = GenerateKey();
                list["testPublicKey"] = secret.substr(0, 128);
                bytes                 = list.dump(2);
                Write(file, bytes);
            }
            else
            {
                // Never echo a private path in the command line or error text.
                try
                {
#ifdef _WIN32
                    auto path = _wgetenv(L"KANS_RELEASE_KEY");
#else
                    auto path = std::getenv("KANS_RELEASE_KEY");
#endif
                    if (!path || !*path)
                        throw Error(Code::Usage, "Missing key");
                    const auto key = fs::canonical(path);
                    for (auto parent = key.parent_path();; parent = parent.parent_path())
                    {
                        if (fs::exists(parent / ".git"))
                            throw Error(Code::Invalid, "Key in repository");
                        if (parent == parent.parent_path())
                            break;
                    }
                    secret = Read(key);
                }
                catch (const std::exception&)
                {
                    throw Error(Code::Invalid, "Cannot read the external release key.");
                }
            }
            auto signedBytes = Sign(secret, bytes);
            Verify(testing ? secret.substr(0, 128) : ReleaseKey, bytes, signedBytes);
            Write(signature, signedBytes);
            return 0;
        }
        if (args.size() == 2 && args[0] == "generate")
        {
            const auto file = Absolute(args[1]);
            for (auto parent = fs::canonical(file.parent_path());; parent = parent.parent_path())
            {
                if (fs::exists(parent / ".git"))
                    throw Error(Code::Usage, "Choose a private folder outside the repository");
                if (parent == parent.parent_path())
                    break;
            }
#ifndef _WIN32
            umask(0077);
#endif
            const auto key = GenerateKey();
            Write(file, key, false);
            const auto pin = key.substr(0, 128);
            std::cout << (json ? Json {{"publicKey", pin}}.dump() : pin) << '\n';
            return 0;
        }
        if (args.size() == 3 && args[0] == "sign")
        {
            auto file      = Absolute(args[2]);
            auto data      = Read(file);
            auto key       = Read(args[1]);
            auto signature = Sign(key, data);
            Verify(key.substr(0, 128), data, signature);
            file += ".sig";
            if (fs::exists(file) && fs::equivalent(args[1], file))
                throw Error(Code::Usage, "Signature file cannot replace the private key");
            Write(file, signature);
            std::cout << (json ? Json {{"signature", file.u8string()}}.dump() : file.u8string()) << '\n';
            return 0;
        }
        throw Error(Code::Usage, "KansHubKey [--json] generate PRIVATE_FILE | sign PRIVATE_FILE versions.json");
    }
    catch (const std::exception& error)
    {
        const auto failure = dynamic_cast<const Error*>(&error);
        int        code    = int(failure ? failure->Reason : Code::Io);
        if (json)
            std::cout << Json {{"error", error.what()}, {"code", code}}.dump(
                             -1, ' ', false, Json::error_handler_t::replace)
                      << '\n';
        else
            std::cerr << error.what() << '\n';
        return code;
    }
}
