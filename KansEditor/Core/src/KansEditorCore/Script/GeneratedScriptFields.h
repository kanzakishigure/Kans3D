#pragma once
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

namespace Kans
{
    inline std::filesystem::path GeneratedScriptFieldsPath(const std::filesystem::path& root)
    {
        return root /
               "Scripts/obj/KansSources/KansScriptCore.Generators/Kans.Generators.ScriptGenerator/ScriptFields.g.cs";
    }

    // Read the generator's comments without loading the project assembly or constructing a script.
    inline nlohmann::json ReadGeneratedScriptFields(const std::filesystem::path& file, const std::string& script = {})
    {
        std::ifstream input(file);
        if (!input)
            throw std::invalid_argument("Build scripts to generate field metadata");
        auto        rows = nlohmann::json::array();
        std::string line;
        while (std::getline(input, line))
        {
            auto marker = line.find("//{");
            if (marker == std::string::npos)
                continue;
            auto row = nlohmann::json::parse(line.substr(marker + 2));
            if (script.empty() || row.at("class") == script)
                rows.push_back(std::move(row));
        }
        if (input.bad())
            throw std::runtime_error("Cannot read " + file.u8string());
        return rows;
    }
} // namespace Kans
