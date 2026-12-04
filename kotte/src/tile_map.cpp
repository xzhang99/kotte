#include "kotte/tile_map.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
//managerhpp#inlcude <filesystem>
//bool reload_all();

    //private:
    //    struct CachedTexture final
    //    {
    //        Texture2D texture{};
    //        std::filesystem::file_time_type last_write_time{};
    //    };

    //    AssetRegistry registry_;
    //    std::unordered_map<AssetId, CachedTexture> textures_;

//assetmanagercpp
//#include <system_error>
//const std::filesystem::path& path = registry_.path(id);
//std::error_code error;
//const auto write_time = std::filesystem::last_write_time(path, error);
//if (error)
//{
//    throw std::runtime_error{
//        "Could not inspect the " + std::string{ to_string(id) } + " texture at "
//            + path.string() + ": " + error.message() };
//}
//const Texture2D loaded = LoadTexture(path.string().c_str());
//if (!IsTextureValid(loaded))
//{
//    throw std::runtime_error{
//        "Could not load the " + std::string{ to_string(id) } + " texture from " + path.string() };
//}
//
//return textures_.emplace(id, CachedTexture{ loaded, write_time }).first->second.texture;
//    }
//bool AssetManager::reload_all(){
//bool any_reloaded = false;
//
//for (auto& [id, entry] : textures_)
//{
//    const std::filesystem::path& path = registry_.path(id);
//    const std::string asset_name{ to_string(id) };
//
//    std::error_code error;
//    const auto current_time = std::filesystem::last_write_time(path, error);
//    if (error)
//    {
//        TraceLog(LOG_WARNING,
//            "ASSET: Could not inspect %s ('%s'): %s; keeping previous texture",
//            asset_name.c_str(), path.string().c_str(), error.message().c_str());
//        continue;
//    }
//
//    if (current_time == entry.last_write_time)
//    {
//        continue;
//    }
//
//    const Texture2D candidate = LoadTexture(path.string().c_str());
//    if (!IsTextureValid(candidate))
//    {
//        TraceLog(LOG_WARNING,
//            "ASSET: Could not reload %s ('%s'); keeping previous texture",
//            asset_name.c_str(), path.string().c_str());
//        continue;
//    }
//
//    UnloadTexture(entry.texture);
//    entry.texture = candidate;
//    entry.last_write_time = current_time;
//    any_reloaded = true;
//
//    TraceLog(LOG_INFO,
//        "ASSET: Reloaded %s ('%s')",
//        asset_name.c_str(), path.string().c_str());
//}
//
//return any_reloaded;
//    }

namespace kotte
{
    TileMap::TileMap(int width, int height)
        : width_{width}
        , height_{height}
    {
        if(width <= 0 || height <= 0){
            throw std::invalid_argument{"Tile map dimensions must be positive."};
        }

        tiles_.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    }

    int TileMap::width() const noexcept{
        return width_;
    }

    int TileMap::height() const noexcept{
        return height_;
    }

    std::size_t TileMap::tile_count() const noexcept{
        return tiles_.size();
    }

    bool TileMap::contains(int x, int y) const noexcept{
        return x >= 0 && x < width_ && y >= 0 && y < height_;
    }

    Tile& TileMap::at(int x, int y){
        return tiles_.at(index(x, y));
    }

    const Tile& TileMap::at(int x, int y) const{
        return tiles_.at(index(x, y));
    }

    TileRange TileMap::tiles_overlapping(Rectangle world_view, int tile_size) const noexcept{
        if(tile_size <= 0){
            return {};
        }

        const float tile_extent = static_cast<float>(tile_size);
        const int first_column = static_cast<int>(std::floor(world_view.x / tile_extent));
        const int first_row = static_cast<int>(std::floor(world_view.y / tile_extent));
        const int past_last_column = static_cast<int>(std::ceil((world_view.x + world_view.width) / tile_extent));
        const int past_last_row = static_cast<int>(std::ceil((world_view.y + world_view.height) / tile_extent));

        return {
            std::clamp(first_column, 0, width_),
            std::clamp(first_row, 0, height_),
            std::clamp(past_last_column, 0, width_),
            std::clamp(past_last_row, 0, height_)
        };
    }

    std::size_t TileMap::index(int x, int y) const{
        if(!contains(x, y)){
            throw std::out_of_range{"Tile coordinates are outside the map."};
        }

        return static_cast<std::size_t>(y) * static_cast<std::size_t>(width_)
            + static_cast<std::size_t>(x);
    }

    TileMap make_room(int width, int height, Random& random){
        TileMap room{width, height};

        for(int y = 0; y < room.height(); ++y){
            for(int x = 0; x < room.width(); ++x){
                Tile& tile = room.at(x, y);
                const bool boundary = x == 0 || y == 0
                    || x == room.width() - 1 || y == room.height() - 1;

                tile.type = boundary ? TileType::wall : TileType::floor;
                tile.variation = random.next<3, std::uint8_t>(); //0-2, returned as an uint8_t
            }
        }

        return room;
    }
}
