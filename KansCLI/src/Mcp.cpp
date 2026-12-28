#include "Tools.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iostream>
#include <thread>
#include "Kans3D/Plugin/PluginManifest.h"

namespace Kans::CLI
{
    namespace
    {
        constexpr auto StatelessVersion = "2026-07-28";
        constexpr auto LegacyVersion    = "2025-11-25";

        Json RpcError(const Json& id, int code, const char* message)
        {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
        }

        std::string ImageData(const fs::path& file)
        {
            std::ifstream input(file, std::ios::binary);
            if (!input)
                throw std::runtime_error("Cannot read rendered PNG " + file.u8string());
            constexpr auto alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string    encoded;
            char           bytes[3];
            while (input.read(bytes, sizeof(bytes)) || input.gcount())
            {
                const auto count  = input.gcount();
                const auto first  = static_cast<unsigned char>(bytes[0]);
                const auto second = count > 1 ? static_cast<unsigned char>(bytes[1]) : 0u;
                const auto third  = count > 2 ? static_cast<unsigned char>(bytes[2]) : 0u;
                encoded += alphabet[first >> 2];
                encoded += alphabet[((first & 3) << 4) | (second >> 4)];
                encoded += count > 1 ? alphabet[((second & 15) << 2) | (third >> 6)] : '=';
                encoded += count > 2 ? alphabet[third & 63] : '=';
            }
            if (input.bad())
                throw std::runtime_error("Cannot read rendered PNG " + file.u8string());
            return encoded;
        }

        Json Call(const ToolDefinition& tool, const Json& params, const InvokeTool& invoke, bool stateless)
        {
            Json result, content = Json::array();
            try
            {
                const auto arguments = params.value("arguments", Json::object());
                CheckArguments(tool, arguments);
                result = invoke(tool.Id, arguments);
                if ((tool.Id == Tool::RenderFrame ||
                     (tool.Id == Tool::Operation && arguments.value("name","") == "capture" &&
                      !arguments.value("args", Json::object()).value("fileOnly", false))) &&
                    !result.contains("error"))
                {
                    auto append = [&](const Json& frame) {
                        auto image = [&](const Json& path) {
                            content.push_back({{"type", "image"},
                                               {"mimeType", "image/png"},
                                               {"data", ImageData(fs::u8path(path.get<std::string>()))}});
                        };
                        image(frame.at("path"));
                        if (frame.contains("measurements") && frame.at("measurements").contains("difference"))
                            image(frame.at("measurements").at("difference"));
                    };
                    if (result.contains("pictures"))
                        for (const auto& frame : result.at("pictures"))
                            append(frame);
                    else
                        append(result);
                    if (result.contains("views"))
                        for (auto& frame : result.at("views"))
                            append(frame);
                }
            }
            catch (const std::invalid_argument& error)
            {
                result = Error("invalid_arguments", error.what());
            }
            catch (const std::exception& error)
            {
                result = Error("tool_failed", error.what());
            }
            content.push_back(
                {{"type", "text"}, {"text", result.dump(-1, ' ', false, Json::error_handler_t::replace)}});
            const bool failed = result.contains("error");
            Json       reply  = {
                {"content", std::move(content)}, {"structuredContent", std::move(result)}, {"isError", failed}};
            if (stateless)
                reply["resultType"] = "complete";
            return reply;
        }
    } // namespace

    void ServeMcp(const BeginExport& begin, const InvokeTool& invoke, const Output& output, std::string* client)
    {
        const Json  capabilities = {{"tools", {{"listChanged", false}}}};
        const Json  server       = {{"name", "KansCLI"}, {"version", PluginEngineVersion}};
        bool        legacy       = false;
        std::string line;
        PendingExport             pending;
        Json                      pendingId;
        std::function<void(Json)> finish;
        bool                      cancelled = false;
        auto                      poll      = [&] {
            try
            {
                auto result = pending(cancelled);
                if (result.is_discarded())
                    return;
                finish(std::move(result));
            }
            catch (const std::exception& error)
            {
                if (cancelled)
                    finish({{"status", "cancelled"},
                            {"error", {{"stage", "Export"}, {"code", "cancelled"}, {"message", error.what()}}}});
                else
                    finish(Error("export_failed", error.what()));
            }
            pending = {};
        };
        for (;;)
        {
            if (pending)
            {
                // Input may block indefinitely. Only this thread touches the project or writes protocol output.
                auto read = std::async(std::launch::async, [&] { return bool(std::getline(std::cin, line)); });
                while (pending && read.wait_for(std::chrono::milliseconds(5)) == std::future_status::timeout)
                    poll();
                if (!read.get())
                    break;
            }
            else if (!std::getline(std::cin, line))
                break;
            const auto request = Json::parse(line, nullptr, false);
            if (request.is_discarded())
            {
                output(RpcError(nullptr, -32700, "Parse error"));
                continue;
            }
            if (!request.is_object() || !request.contains("jsonrpc") || request["jsonrpc"] != "2.0" ||
                !request.contains("method") || !request["method"].is_string())
            {
                output(RpcError(nullptr, -32600, "Invalid request"));
                continue;
            }
            const auto method = request["method"].get<std::string>();
            if (method == "notifications/cancelled" && pending && request.contains("params") &&
                request["params"].contains("requestId") && request["params"]["requestId"] == pendingId)
            {
                cancelled = true;
                poll();
                continue;
            }
            if (!request.contains("id"))
                continue;
            const auto& id = request["id"];
            if (!id.is_string() && !id.is_number_integer() && !id.is_null())
            {
                output(RpcError(nullptr, -32600, "Invalid request id"));
                continue;
            }
            const auto params = request.value("params", Json::object());
            if (!params.is_object())
            {
                output(RpcError(id, -32602, "Invalid params"));
                continue;
            }
            const auto meta = params.value("_meta", Json::object());
            const bool stateless =
                !legacy || (meta.is_object() && meta.contains("io.modelcontextprotocol/protocolVersion") &&
                            meta["io.modelcontextprotocol/protocolVersion"] == StatelessVersion);
            Json result;
            if (method == "initialize")
            {
                if (!params.contains("protocolVersion") || !params["protocolVersion"].is_string())
                {
                    output(RpcError(id, -32602, "Expected protocolVersion"));
                    continue;
                }
                if (client && params.contains("clientInfo"))
                {
                    const auto& info = params.at("clientInfo");
                    if (info.is_object() && info.contains("name") && info.at("name").is_string())
                        *client = info.at("name").get<std::string>();
                }
                legacy = true;
                result = {{"protocolVersion", LegacyVersion}, {"serverInfo", server}, {"capabilities", capabilities}};
            }
            else if (method == "ping" && !stateless)
                result = Json::object();
            else if (method == "server/discover")
                result = {{"resultType", "complete"},
                          {"supportedVersions", {StatelessVersion}},
                          {"capabilities", capabilities},
                          {"_meta", {{"io.modelcontextprotocol/serverInfo", server}}}};
            else if (method == "tools/list")
            {
                Json tools = Json::array();
                for (const auto& definition : Definitions())
                    tools.push_back({{"name", definition.Name},
                                     {"description", definition.Description},
                                     {"inputSchema", definition.Schema}});
                result = {{"tools", std::move(tools)}};
                if (stateless)
                    result["resultType"] = "complete";
            }
            else if (method == "tools/call")
            {
                if (!params.contains("name") || !params["name"].is_string())
                {
                    output(RpcError(id, -32602, "Expected tool name"));
                    continue;
                }
                const auto& definitions = Definitions();
                const auto  tool = std::find_if(definitions.begin(), definitions.end(), [&](const auto& definition) {
                    return params["name"] == definition.Name;
                });
                if (tool == definitions.end())
                {
                    output(RpcError(id, -32602, "Unknown tool"));
                    continue;
                }
                const auto arguments = params.value("arguments", Json::object());
                auto       name      = params.at("name").get<std::string>();
                bool       generic   = tool->Id == Tool::Operation;
                if (generic && arguments.is_object() && arguments.contains("name") && arguments.at("name").is_string())
                    name = arguments.at("name").get<std::string>();
                if (begin && (name == "export" || name == "export_run"))
                {
                    try
                    {
                        CheckArguments(*tool, arguments);
                        if (pending)
                            throw std::runtime_error("An export is already running");
                        auto args = generic ? arguments.value("args", Json::object()) : arguments;
                        pending   = begin(name, args);
                        pendingId = id;
                        cancelled = false;
                        finish    = [&, id, params, stateless, tool](Json value) {
                            auto reply =
                                Call(*tool, params, [&](Tool, const Json&) { return std::move(value); }, stateless);
                            output({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(reply)}});
                        };
                        poll();
                        continue;
                    }
                    catch (const std::exception& error)
                    {
                        result = Call(
                            *tool,
                            params,
                            [&](Tool, const Json&) { return Error("export_failed", error.what()); },
                            stateless);
                    }
                }
                else if (pending && tool->Id != Tool::ProjectInfo)
                    result = Call(
                        *tool,
                        params,
                        [](Tool, const Json&) { return Error("export_busy", "Project is busy exporting"); },
                        stateless);
                else
                    result = Call(*tool, params, invoke, stateless);
                if (pending)
                    poll();
            }
            else
            {
                output(RpcError(id, -32601, "Method not found"));
                continue;
            }
            output({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}});
        }
        cancelled = true;
        while (pending)
        {
            poll();
            if (pending)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
} // namespace Kans::CLI
