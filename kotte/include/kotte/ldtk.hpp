#pragma once
#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <filesystem>
#include <string_view>

namespace kotte
{
class LdtkProject final
{
  public:
    explicit LdtkProject(std::filesystem::path project_path);

    [[nodiscard]] const std::filesystem::path &path() const noexcept;
    [[nodiscard]] const nlohmann::json &root() const noexcept;
    [[nodiscard]] std::size_t level_count() const;
    [[nodiscard]] const nlohmann::json &level(std::size_t index) const;

    [[nodiscard]] static const nlohmann::json &find_layer(const nlohmann::json &level_json,
                                                          std::string_view identifier);

  private:
    std::filesystem::path project_path_;
    nlohmann::json root_;
};
} // namespace kotte
