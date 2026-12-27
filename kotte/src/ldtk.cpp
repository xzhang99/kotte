#include "kotte/ldtk.hpp"

#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <cctype>

namespace kotte
{
LdtkProject::LdtkProject(std::filesystem::path project_path) : project_path_{std::move(project_path)}
{
    std::ifstream file{project_path_};
    if (!file.is_open())
    {
        throw std::runtime_error{"Could not open LDtk project: " + project_path_.string()};
    }

    root_ = nlohmann::json::parse(file);
    if (!root_.contains("levels") || !root_.at("levels").is_array())
    {
        throw std::runtime_error{"LDtk project is missing a valid 'levels' array: " + project_path_.string()};
    }
}

const std::filesystem::path &LdtkProject::path() const noexcept
{
    return project_path_;
}

const nlohmann::json &LdtkProject::root() const noexcept
{
    return root_;
}

std::size_t LdtkProject::level_count() const
{
    return root_.at("levels").size();
}

const nlohmann::json &LdtkProject::level(std::size_t index) const
{
    const auto &levels = root_.at("levels");
    if (index >= levels.size())
    {
        throw std::out_of_range{"Requested LDtk level index " + std::to_string(index) + " out of " +
                                std::to_string(levels.size())};
    }
    return levels.at(index);
}

const nlohmann::json& LdtkProject::find_layer(
    const nlohmann::json& level_json,
    std::string_view identifier)
{
    const auto equals_ignore_case = [](std::string_view left, std::string_view right) noexcept
        {
            if (left.size() != right.size())
            {
                return false;
            }
            for (std::size_t i = 0; i < left.size(); ++i)
            {
                if (std::tolower(static_cast<unsigned char>(left[i]))
                    != std::tolower(static_cast<unsigned char>(right[i])))
                {
                    return false;
                }
            }
            return true;
        };

    const auto& layers = level_json.at("layerInstances");
    for (const auto& layer : layers)
    {
        if (equals_ignore_case(layer.at("__identifier").get<std::string>(), identifier))
        {
            return layer;
        }
    }

    throw std::runtime_error{
        "LDtk level is missing required layer: '" + std::string{ identifier } + "'" };
}
} // namespace kotte
