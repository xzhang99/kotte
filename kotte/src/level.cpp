#include "kotte/level.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace kotte
{
    namespace
    {
        [[nodiscard]] bool equals_ignore_case(std::string_view left, std::string_view right) noexcept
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
        }

        [[nodiscard]] std::optional<std::string> find_string_field(
            const nlohmann::json& entity_instance,
            std::string_view field_name)
        {
            if (!entity_instance.contains("fieldInstances"))
            {
                return std::nullopt;
            }

            for (const auto& field : entity_instance.at("fieldInstances"))
            {
                if (!equals_ignore_case(field.at("__identifier").get<std::string>(), field_name))
                {
                    continue;
                }

                const auto& value = field.at("__value");
                if (value.is_string())
                {
                    return value.get<std::string>();
                }
            }

            return std::nullopt;
        }

        [[nodiscard]] EnemyBehaviour parse_enemy_behaviour(const std::optional<std::string>& raw)
        {
            if (!raw.has_value() || equals_ignore_case(*raw, "patrol"))
            {
                return EnemyBehaviour::patrol;
            }
            if (equals_ignore_case(*raw, "pursue"))
            {
                return EnemyBehaviour::pursue;
            }
            if (equals_ignore_case(*raw, "kamikaze"))
            {
                return EnemyBehaviour::kamikaze;
            }

            throw std::runtime_error{ "Unknown enemy behaviour in LDtk: '" + *raw + "'" };
        }

        [[nodiscard]] std::vector<GridPosition> read_intgrid_positions(
            const nlohmann::json& layer_json,
            int expected_width,
            int expected_height)
        {
            const auto& csv = layer_json.at("intGridCsv");
            const std::size_t expected_count =
                static_cast<std::size_t>(expected_width) * static_cast<std::size_t>(expected_height);

            if (csv.size() != expected_count)
            {
                throw std::runtime_error{
                    "LDtk IntGrid layer '" + layer_json.at("__identifier").get<std::string>()
                    + "' size mismatch." };
            }

            std::vector<GridPosition> positions;
            for (std::size_t index = 0; index < csv.size(); ++index)
            {
                if (csv.at(index).get<int>() != 0)
                {
                    positions.push_back({
                        static_cast<int>(index % static_cast<std::size_t>(expected_width)),
                        static_cast<int>(index / static_cast<std::size_t>(expected_width))
                        });
                }
            }
            return positions;
        }
    }

    Level load_level(const LdtkProject& project, std::size_t level_index)
    {
        const auto& level_json = project.level(level_index);
        const auto& wall_layer = LdtkProject::find_layer(level_json, "wall");
        const auto& crates_layer = LdtkProject::find_layer(level_json, "crates");
        const auto& entities_layer = LdtkProject::find_layer(level_json, "entities");

        Level level;
        level.name = level_json.at("identifier").get<std::string>();
        level.width = wall_layer.at("__cWid").get<int>();
        level.height = wall_layer.at("__cHei").get<int>();

        if (level.width < 10 || level.height < 10)
        {
            throw std::runtime_error{
                "LDtk level '" + level.name + "' must be at least 10x10 tiles." };
        }

        level.walls = read_intgrid_positions(wall_layer, level.width, level.height);
        level.crates = read_intgrid_positions(crates_layer, level.width, level.height);

        const auto is_wall = [&level](GridPosition pos)
            {
                return std::ranges::find(level.walls, pos) != level.walls.end();
            };

        // Ignore crates accidentally painted on top of wall tiles.
        std::erase_if(level.crates, is_wall);

        bool found_player = false;
        for (const auto& instance : entities_layer.at("entityInstances"))
        {
            const std::string identifier = instance.at("__identifier").get<std::string>();
            const auto& grid = instance.at("__grid");
            const GridPosition pos{
                grid.at(0).get<int>(),
                grid.at(1).get<int>()
            };

            if (pos.column < 0 || pos.column >= level.width
                || pos.row < 0 || pos.row >= level.height)
            {
                throw std::runtime_error{
                    "LDtk entity '" + identifier + "' is outside level bounds." };
            }

            if (is_wall(pos))
            {
                throw std::runtime_error{
                    "LDtk entity '" + identifier + "' cannot be placed on a wall tile." };
            }

            if (equals_ignore_case(identifier, "player"))
            {
                if (found_player)
                {
                    throw std::runtime_error{
                        "LDtk level '" + level.name + "' contains multiple player spawns." };
                }
                level.player_spawn = pos;
                found_player = true;
            }
            else if (equals_ignore_case(identifier, "enemy"))
            {
                const EnemyBehaviour behaviour =
                    parse_enemy_behaviour(find_string_field(instance, "behaviour"));
                level.enemies.push_back({ pos, behaviour });
            }
            else if (equals_ignore_case(identifier, "pickup"))
            {
                const std::string kind =
                    find_string_field(instance, "kind").value_or("range");
                level.pickups.push_back({ pos, kind });
            }
        }

        if (!found_player)
        {
            throw std::runtime_error{
                "LDtk level '" + level.name + "' is missing a 'player' entity." };
        }

        return level;
    }

    TileMap make_tile_map(const Level& level)
    {
        TileMap map{ level.width, level.height };

        for (int y = 0; y < map.height(); ++y)
        {
            for (int x = 0; x < map.width(); ++x)
            {
                Tile& tile = map.at(x, y);
                tile.type = TileType::floor;
                tile.variation = static_cast<std::uint8_t>((x + y) % 3);
            }
        }

        for (const GridPosition& wall : level.walls)
        {
            if (map.contains(wall.column, wall.row))
            {
                map.at(wall.column, wall.row).type = TileType::wall;
            }
        }

        return map;
    }
}
