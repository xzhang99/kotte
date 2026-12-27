#pragma once
#pragma once

#include "kotte/entity.hpp"
#include "kotte/ldtk.hpp"
#include "kotte/tile_map.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace kotte
{
struct GridPosition final
{
    int column = 0;
    int row = 0;

    [[nodiscard]] bool operator==(const GridPosition &) const noexcept = default;
};

struct EnemySpawn final
{
    GridPosition position{};
    EnemyBehaviour behaviour = EnemyBehaviour::patrol;
};

struct PickupSpawn final
{
    GridPosition position{};
    std::string kind = "range";
};

struct Level final
{
    std::string name;
    int width = 0;
    int height = 0;
    std::vector<GridPosition> walls;
    std::vector<GridPosition> crates;
    GridPosition player_spawn{};
    std::vector<EnemySpawn> enemies;
    std::vector<PickupSpawn> pickups;
};

[[nodiscard]] Level load_level(const LdtkProject &project, std::size_t level_index = 0);
[[nodiscard]] TileMap make_tile_map(const Level &level);
} // namespace kotte
