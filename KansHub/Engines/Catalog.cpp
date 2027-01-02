#include <set>
#include "Internal.h"
#include "Signing.h"

namespace Kans::Hub
{
    namespace
    {
        void Require(bool ok, const std::string& field)
        {
            if (!ok)
                throw Error(Code::Invalid, "Invalid catalog " + field);
        }

        void Validate(const Json& list, const std::string& base)
        {
            std::set<std::string> ids;
            Require(list.at("versions").is_array(), "versions");
            for (const auto& version : list.at("versions"))
            {
                const auto id = version.at("id").get<std::string>();
                Require(!id.empty() && ids.insert(id).second, "version " + id);
                Require(version.at("minimumWindows").is_number_unsigned() &&
                            version.at("minimumWindows").get<uint64_t>() <= UINT32_MAX,
                        "Windows build for " + id);
                Require(version.at("notes").is_string(), "notes for " + id);
                const auto& components = version.at("components");
                Require(components.is_object() && components.contains("engine"), "engine component for " + id);
                for (const auto& [name, parts] : components.items())
                {
                    Require(!name.empty() && parts.is_array() && !parts.empty(), "parts for " + name);
                    for (const auto& part : parts)
                    {
                        Require(part.at("size").is_number_unsigned() && part.at("size").get<uint64_t>() > 0 &&
                                    part.at("size").get<uint64_t>() <= (uint64_t {2} << 30),
                                "part size for " + name);
                        Require(part.at("unpacked").is_number_unsigned(), "unpacked bytes for " + name);
                        Require(IsContentDigest(part.at("sha256").get<std::string>()), "SHA-256 for " + name);
                        Address(base, part.at("url").get<std::string>());
                    }
                }
            }
        }
    } // namespace

    std::string Address(const std::string& base, const std::string& name)
    {
        auto              url     = name.find("://") == std::string::npos ? base + "/" + name : name;
        const std::string local   = "http://127.0.0.1:";
        const auto        portEnd = url.find_first_not_of("0123456789", local.size());
        const bool        loopback =
            url.rfind(local, 0) == 0 && portEnd > local.size() && portEnd < url.size() && url[portEnd] == '/';
        if (name.empty() || url.find_first_of("\r\n\t ") != std::string::npos || url.find('\0') != std::string::npos ||
            (url.rfind("https://", 0) != 0 && !loopback))
            throw Error(Code::Invalid, "Expected an HTTPS release address");
        return url;
    }

    std::string Library::Base() const
    {
        return State(Home).value("base",
                                 std::string("https://github.com/kanzakishigure/Kans3D/releases/latest/download"));
    }

    void Library::SetBase(const std::string& url) const
    {
        auto lock = Lock(Home / "hub.lock");
        auto data = State(Home);
        auto base = url;
        while (!base.empty() && base.back() == '/')
            base.pop_back();
        Address(base, "versions.json");
        data["base"] = base;
        Save(Home, data);
    }

    Json Library::Available(const Callback& report) const
    {
        Json signedList;
        return VerifiedCatalog(signedList, report);
    }

    Json Library::VerifiedCatalog(Json& signedList, const Callback& report) const
    {
        auto base = Base();
        try
        {
            if (signedList.is_null())
            {
                auto url   = Address(base, "versions.json");
                signedList = {{"bytes", Fetch(url, report)}, {"signature", Fetch(url + ".sig", report)}};
            }
            else
                Notify(report, {"catalog", "Saved installation catalog"});
            const auto& bytes = signedList.at("bytes").get_ref<const std::string&>();
            Verify(PublicKey, bytes, signedList.at("signature").get<std::string>());
            auto data = Json::parse(bytes);
            Validate(data, base);
            return data;
        }
        catch (const Json::exception& error)
        {
            throw Error(Code::Invalid, std::string("Invalid versions.json: ") + error.what());
        }
    }
} // namespace Kans::Hub
