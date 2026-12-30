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
