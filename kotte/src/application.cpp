#include "kotte/application.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <format>
#include <raymath.h>
#include <string>
#include <utility>

namespace kotte
{
    Application::Application(
        int width,
        int height,
        std::string_view title,
        const Config& config,
        int target_fps)
        : window_{ width, height, title, target_fps }
        , input_{ config}
        , camera_{ window_.size() }
        , random_{ static_cast<std::uint64_t>(config.seed) }
        , map_{ make_room(
            static_cast<int>(config.tile_map_width),
            static_cast<int>(config.tile_map_height),
            random_) }
        , spatial_grid_{ {
            static_cast<float>(map_.width() * tile_size_),
            static_cast<float>(map_.height() * tile_size_) }, spatial_cell_size_ }
        , config_{ config }
    {
        initialize_input();
        populate_entities();
        initialize_enemies();
    }

    void Application::run()
    {
        while (!window_.should_close() && !exit_requested_)
        {
            run_frame(GetFrameTime());
        }
    }

    void Application::run_frame(float delta_time)
    {
        // Full frame order:
        // 1. Reset frame-local state.
        // 2. Translate input into gameplay intent.
        // 3. Update ordinary gameplay and queue structural requests.
        // 4. Update timed gameplay independently of camera visibility.
        // 5. Resolve gameplay facts into response decisions.
        // 6. Apply structural mutations at one synchronization point.
        // 7. Update presentation state from the synchronized world.
        // 8. Extract, sort, and draw this frame's presentation values.
        //
        // Keeping one call site per phase makes event lifetime and mutation
        // boundaries visible as the simulation grows.
        begin_frame();
        collect_frame_actions();
        update_gameplay(delta_time);
        update_timed_gameplay(delta_time);
        resolve_gameplay_facts();
        apply_structural_mutations();
        update_presentation(delta_time);
        render();
    }

    void Application::begin_frame() noexcept
    {
        // Every request must be consumed by the previous frame's mutation phase.
        assert(place_bomb_requests_.empty());
        assert(bomb_detonated_facts_.empty());
        assert(square_blast_facts_.empty());
        assert(destroy_entity_requests_.empty());
        frame_actions_ = {};
        collision_diagnostics_ = {};
        player_hit_this_frame_ = false;
    }

    void Application::collect_frame_actions() noexcept
    {
        if (input_.pressed(Action::quit))
        {
            request_exit();
        }

        if (round_state_ != RoundState::playing)
        {
            return;
        }

        frame_actions_.place_bomb = input_.pressed(Action::place_bomb);
        frame_actions_.player_movement_direction = input_.get(Direction::move);

    }

    void Application::update_gameplay(float delta_time)
    {
        if (round_state_ != RoundState::playing)
        {
            return;
        }
        // The player and every enemy are movers; each asks its own collision question.
        update_player(delta_time);
        update_bombs(delta_time);
        update_enemies(delta_time);
        check_player_enemy_contact();
        check_player_pickup_contact();
        queue_bomb_placement();
    }

    void Application::update_timed_gameplay(float delta_time)
    {
        if (round_state_ != RoundState::playing)
        {
            return;
        }
        // This list is independent of camera queries, so off-screen fuses advance.
        for (const EntityHandle bomb_handle : active_bomb_handles_)
        {
            Entity* bomb = entities_.try_get(bomb_handle);
            if (bomb == nullptr || !bomb->bomb_state.has_value()
                || bomb->bomb_state->detonation_requested)
            {
                continue;
            }

            BombState& state = *bomb->bomb_state;
            state.fuse_remaining -= delta_time;
            if (state.fuse_remaining > 0.0f)
            {
                continue;
            }

            state.fuse_remaining = 0.0f;
            state.detonation_requested = true;

            // The fact owns every value needed by later phases; it does not
            // borrow the bomb that will eventually request its own destruction.
            bomb_detonated_facts_.push_back({
                bomb_handle,
                state.owner,
                bomb->world_position,
                state.blast_range
                });
        }

        //countdown and timed gameplay phase
        for (const EntityHandle enemy_handle : enemy_handles_)
        {
            Entity* enemy = entities_.try_get(enemy_handle);
            if (enemy == nullptr
                || enemy->enemy_behaviour != EnemyBehaviour::kamikaze
                || enemy->kamikaze_state != KamikazeState::charging)
            {
                continue;
            }

            enemy->explosion_timer -= delta_time;
            if (enemy->explosion_timer > 0.0f)
            {
                continue;
            }

            enemy->explosion_timer = 0.0f;
            enemy->kamikaze_state = KamikazeState::detonating;
                //only push the event here, not killing the object
                square_blast_facts_.push_back({
                    enemy_handle,
                    enemy->world_position,
                    kamikaze_blast_radius_tiles_
                    }); 
        }
    }

    bool Application::blast_tile_is_blocked_by_wall(
        int origin_column,
        int origin_row,
        int target_column,
        int target_row) const noexcept
    {
        if (!map_.contains(target_column, target_row)
            || map_.at(target_column, target_row).type == TileType::wall)
        {
            return true;
        }

        const int delta_col = target_column - origin_column;
        const int delta_row = target_row - origin_row;
        const int steps = std::max(std::abs(delta_col), std::abs(delta_row));
        if (steps == 0)
        {
            return false;
        }

        const Vector2 start = tile_centre(origin_column, origin_row);
        const Vector2 end = tile_centre(target_column, target_row);
        const float tile_extent = static_cast<float>(tile_size_);
        const int samples = steps * 4 + 1;

        int prev_col = origin_column;
        int prev_row = origin_row;

        for (int i = 1; i < samples; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(samples);
            const float sample_x = start.x + (end.x - start.x) * t;
            const float sample_y = start.y + (end.y - start.y) * t;
            const int col = static_cast<int>(std::floor(sample_x / tile_extent));
            const int row = static_cast<int>(std::floor(sample_y / tile_extent));

            if (!map_.contains(col, row) || map_.at(col, row).type == TileType::wall)
            {
                return true;
            }

            if (col != prev_col && row != prev_row)
            {
                const bool wall_a = !map_.contains(prev_col, row)
                    || map_.at(prev_col, row).type == TileType::wall;
                const bool wall_b = !map_.contains(col, prev_row)
                    || map_.at(col, prev_row).type == TileType::wall;
                if (wall_a && wall_b)
                {
                    return true;
                }
            }

            prev_col = col;
            prev_row = row;
        }

        return false;
    }

    void Application::resolve_gameplay_facts()
    {
        for (const SquareBlastFact& fact : square_blast_facts_)
        {
            const float tile_extent = static_cast<float>(tile_size_);
            const int centre_column = static_cast<int>(std::floor(fact.world_position.x / tile_extent));
            const int centre_row = static_cast<int>(std::floor(fact.world_position.y / tile_extent));
            const int radius = static_cast<int>(fact.radius_tiles);

            BlastEffect effect;
            effect.remaining_seconds = blast_effect_seconds_;

            for (int row = centre_row - radius; row <= centre_row + radius; ++row)
            {
                for (int column = centre_column - radius; column <= centre_column + radius; ++column)
                {
                    if (blast_tile_is_blocked_by_wall(centre_column, centre_row, column, row))
                    {
                        continue;
                    }

                    effect.tile_centres.push_back(tile_centre(column, row));

                    const Rectangle tile_bounds{
                        static_cast<float>(column) * tile_extent,
                        static_cast<float>(row) * tile_extent,
                        tile_extent,
                        tile_extent
                    };

                    const SpatialQuery contacts = spatial_grid_.query(tile_bounds);
                    for (const EntityHandle handle : contacts.entity_handles)
                    {
                        Entity* candidate = entities_.try_get(handle);
                        if (candidate == nullptr
                            || !CheckCollisionRecs(tile_bounds, entity_collision_bounds(*candidate)))
                        {
                            continue;
                        }

                        switch (candidate->kind)
                        {
                        case EntityKind::bomb:
                            if (candidate->bomb_state.has_value()
                                && !candidate->bomb_state->detonation_requested)
                            {
                                BombState& state = *candidate->bomb_state;
                                state.fuse_remaining = 0.0f;
                                state.detonation_requested = true;
                                bomb_detonated_facts_.push_back({
                                    handle,
                                    state.owner,
                                    candidate->world_position,
                                    state.blast_range
                                    });
                            }
                            break;
                        case EntityKind::enemy:
                        case EntityKind::crate:
                            destroy_entity_requests_.push_back({ handle });
                            break;
                        case EntityKind::player:
                            player_hit_this_frame_ = true;
                            break;
                        case EntityKind::pickup:
                            break;
                        }
                    }
                }
            }

            blast_effects_.push_back(std::move(effect));
            destroy_entity_requests_.push_back({ fact.attacker });
        }
        square_blast_facts_.clear();

        for (std::size_t i = 0; i < bomb_detonated_facts_.size(); ++i)
        {
            const BombDetonated fact = bomb_detonated_facts_[i];
            BlastEffect effect;
            effect.remaining_seconds = blast_effect_seconds_;
            effect.tile_centres.reserve(static_cast<std::size_t>(fact.blast_range) * 4 + 1);

            const float tile_extent = static_cast<float>(tile_size_);
            const int origin_column = static_cast<int>(std::floor(fact.world_position.x / tile_extent));
            const int origin_row = static_cast<int>(std::floor(fact.world_position.y / tile_extent));
            (void)resolve_blast_tile(effect, origin_column, origin_row);

            // The detonating bomb must disappear even if its presentation or
            // collision bounds change independently of blast-tile detection.
            destroy_entity_requests_.push_back({ fact.bomb });

            append_blast_ray(effect, origin_column, origin_row, 0, -1, fact.blast_range);
            append_blast_ray(effect, origin_column, origin_row, 1, 0, fact.blast_range);
            append_blast_ray(effect, origin_column, origin_row, 0, 1, fact.blast_range);
            append_blast_ray(effect, origin_column, origin_row, -1, 0, fact.blast_range);

            blast_effects_.push_back(std::move(effect));
        }
        bomb_detonated_facts_.clear();

        if (round_state_ == RoundState::playing && player_hit_this_frame_)
        {
            destroy_entity_requests_.push_back({ player_handle_ });
        }
    }

    void Application::apply_structural_mutations()
    {
        if (frame_actions_.select_gameplay_config)
        {
            stress_mode_ = false;
            restart_round();
            return;
        }
        if (frame_actions_.select_stress_config)
        {
            stress_mode_ = true;
            restart_round();
            return;
        }
        if (frame_actions_.restart_round)
        {
            restart_round();
            return;
        }

        // Entity storage and every derived index change only at this boundary.
        apply_entity_destructions();
        if (round_state_ == RoundState::playing)
        {
            // Priority rule: player death takes priority over objective completion
            // if both happen in the same frame.
            if (player_hit_this_frame_ || !entities_.contains(player_handle_))
            {
                round_state_ = RoundState::lost;
            }
            else if (enemy_handles_.empty())
            {
                round_state_ = RoundState::won;
            }
        }

        if (round_state_ != RoundState::playing)
        {
            place_bomb_requests_.clear();
        }
        apply_bomb_placements();
    }

    void Application::update_presentation(float delta_time)
    {
        for (BlastEffect& effect : blast_effects_)
        {
            effect.remaining_seconds -= delta_time;
        }
        std::erase_if(blast_effects_, [](const BlastEffect& effect)
            {
                return effect.remaining_seconds <= 0.0f;
            });

        update_camera(delta_time);
    }

    void Application::update_player(float delta_time)
    {
        const Vector2 direction = frame_actions_.player_movement_direction;

        Entity& player_entity = player();
        const Rectangle old_world_bounds = entity_world_bounds(player_entity);
        const Vector2 displacement = direction * (player_speed_ * delta_time);

        // Separate proposals let a clear axis slide along a blocked one.
        if (displacement.x != 0.0f)
        {
            try_move_player({ displacement.x, 0.0f });
        }
        if (displacement.y != 0.0f)
        {
            try_move_player({ 0.0f, displacement.y });
        }

        const Rectangle player_bounds = entity_world_bounds(player_entity);
        const Vector2 bounds_offset = player_entity.world_position - Vector2{ player_bounds.x, player_bounds.y };
        const float floor_left = static_cast<float>(tile_size_);
        const float floor_top = static_cast<float>(tile_size_);
        const float floor_right = static_cast<float>((map_.width() - 1) * tile_size_);
        const float floor_bottom = static_cast<float>((map_.height() - 1) * tile_size_);
        const Vector2 minimum_position{ floor_left + bounds_offset.x, floor_top + bounds_offset.y };
        const Vector2 maximum_position{ floor_right - bounds_offset.x, floor_bottom };
        player_entity.world_position = Vector2Clamp(player_entity.world_position, minimum_position, maximum_position);

        const Rectangle new_world_bounds = entity_world_bounds(player_entity);
        spatial_grid_.update(player_handle_, old_world_bounds, new_world_bounds);

        for (const EntityHandle bomb_handle : active_bomb_handles_)
        {
            Entity* bomb = entities_.try_get(bomb_handle);
            if (bomb == nullptr || !bomb->bomb_state.has_value() || !bomb->bomb_state->owner_overlapping)
            {
                continue;
            }

            const Entity* owner = entities_.try_get(bomb->bomb_state->owner);
            if (owner == nullptr
                || !CheckCollisionRecs(entity_collision_bounds(*owner), entity_collision_bounds(*bomb)))
            {
                bomb->bomb_state->owner_overlapping = false;
            }
        }
    }

    void Application::try_move_player(Vector2 axis_displacement)
    {
        if (axis_displacement.x == 0.0f && axis_displacement.y == 0.0f)
        {
            return;
        }

        Entity& player_entity = player();
        const Vector2 proposed_position = player_entity.world_position + axis_displacement;

        // Detect possible contacts using the mover's proposed collision bounds.
        if (entity_movement_is_blocked(player_handle_, proposed_position))
        {   
            Entity probe = player_entity;
            probe.world_position = proposed_position;
            const Rectangle proposed_bounds = entity_collision_bounds(probe);
            const SpatialQuery query = spatial_grid_.query(proposed_bounds);
            ++collision_diagnostics_.blocked_moves;

            for (const EntityHandle handle : query.entity_handles)
            {
                Entity* candidate = entities_.try_get(handle);
                if (candidate == nullptr || candidate->kind != EntityKind::bomb
                    || !candidate->bomb_state.has_value()
                    || candidate->bomb_state->owner_overlapping
                    || candidate->bomb_state->is_moving)//lock the bomb direction once the key is pressed per frame,incase the player presses WD at the same time causing it to overwritten the previous frame
                {
                    continue;
                }
                if (CheckCollisionRecs(proposed_bounds, entity_collision_bounds(*candidate)))
                {
                    candidate->bomb_state->is_moving = true;
                    if (std::abs(axis_displacement.x) >= std::abs(axis_displacement.y))
                    {
                        candidate->bomb_state->move_direction = axis_displacement.x > 0.0f
                            ? CardinalDirection::right : CardinalDirection::left;
                    }
                    else
                    {
                        candidate->bomb_state->move_direction = axis_displacement.y > 0.0f
                            ? CardinalDirection::down : CardinalDirection::up;
                    }
                }
            }

            return;
        }

        // Accept the clear proposal; grid synchronization happens after both axes.
        player_entity.world_position = proposed_position;
    }

    void Application::update_bombs(float delta_time)
    {
        for (const EntityHandle bomb_handle : active_bomb_handles_)
        {
            Entity* bomb = entities_.try_get(bomb_handle);
            if (bomb == nullptr || !bomb->bomb_state.has_value() || !bomb->bomb_state->is_moving)
            {
                continue;
            }

            const Rectangle old_world_bounds = entity_world_bounds(*bomb);
            const Vector2 step = cardinal_vector(bomb->bomb_state->move_direction) * (bomb_slide_speed_ * delta_time);
            const Vector2 proposed_position = bomb->world_position + step;

            
            bool hit_mover = false;
            Entity probe = *bomb;
            probe.world_position = proposed_position;
            const Rectangle proposed_bounds = entity_collision_bounds(probe);
            for (const EntityHandle candidate_handle :
            spatial_grid_.query(proposed_bounds).entity_handles)
            {
                const Entity* candidate = entities_.try_get(candidate_handle);
                if (candidate != nullptr 
                    && (candidate->kind == EntityKind::enemy || candidate ->kind == EntityKind::player)
                    && CheckCollisionRecs(proposed_bounds, entity_collision_bounds(*candidate)))
                {
                    hit_mover = true;
                    break;
                }
            }

            
            if (hit_mover|| entity_movement_is_blocked(bomb_handle, proposed_position))
            {
                bomb->bomb_state->is_moving = false;
                continue;
            }

            bomb->world_position = proposed_position;
            const Rectangle new_world_bounds = entity_world_bounds(*bomb);
            spatial_grid_.update(bomb_handle, old_world_bounds, new_world_bounds);
        }
    }

    void Application::update_enemies(float delta_time)
    {
        const Entity* player_entity = entities_.try_get(player_handle_);

        for (const EntityHandle enemy_handle : enemy_handles_)
        {
            ++collision_diagnostics_.enemy_updates;
            ++collision_diagnostics_.movement_attempts;

            Entity& enemy = entity(enemy_handle);

            if (enemy.enemy_behaviour == EnemyBehaviour::kamikaze
                && enemy.kamikaze_state == KamikazeState::searching
                && player_entity != nullptr)
            {
                const float distance_to_player = Vector2Distance(
                    enemy.world_position,
                    player_entity->world_position);
                if (distance_to_player <= kamikaze_detect_radius_)
                {
                    enemy.kamikaze_state = KamikazeState::charging;
                    enemy.explosion_timer = kamikaze_fuse_seconds_;
                    enemy.decision_timer = 0.0f;
                }
            }

            const bool should_pursue = (enemy.enemy_behaviour == EnemyBehaviour::pursue)
                || (enemy.enemy_behaviour == EnemyBehaviour::kamikaze
                    && enemy.kamikaze_state == KamikazeState::charging);

            if (should_pursue)
            {
                enemy.decision_timer -= delta_time;
                if (enemy.decision_timer <= 0.0f)
                {
                    enemy.movement_heading = pursuit_enemy_direction(
                        enemy.world_position,
                        enemy.movement_heading);
                    enemy.decision_timer = enemy_decision_interval_;
                }
            }

            const Rectangle old_world_bounds = entity_world_bounds(enemy);
            const Vector2 direction = cardinal_vector(enemy.movement_heading);
            const float current_speed = enemy_movement_speed(enemy);
            const Vector2 displacement = direction * (current_speed * delta_time);
            const Vector2 proposed_position = enemy.world_position + displacement;

            if (entity_movement_is_blocked(enemy_handle, proposed_position))
            {
                ++collision_diagnostics_.blocked_moves;
                ++collision_diagnostics_.enemy_turns;
                enemy.movement_heading = different_enemy_direction(enemy.movement_heading);
                enemy.decision_timer = enemy_decision_interval_;
                continue;
            }

            enemy.world_position = proposed_position;
            const Rectangle new_world_bounds = entity_world_bounds(enemy);
            spatial_grid_.update(enemy_handle, old_world_bounds, new_world_bounds);
        }
    }

    void Application::check_player_enemy_contact()
    {
        const Entity* player_entity = entities_.try_get(player_handle_);
        if (player_entity == nullptr)
        {
            return;
        }

        const Rectangle player_bounds = entity_collision_bounds(*player_entity);

        const SpatialQuery candidates = spatial_grid_.query(player_bounds);

        for (const EntityHandle handle : candidates.entity_handles)
        {
            const Entity* candidate = entities_.try_get(handle);
            if (candidate == nullptr || candidate->kind != EntityKind::enemy)
            {
                continue;
            }

            if (CheckCollisionRecs(player_bounds, entity_collision_bounds(*candidate)))
            {
                player_hit_this_frame_ = true;
                return;
            }
        }
    }

    void Application::check_player_pickup_contact()
    {
        const Entity* player_entity = entities_.try_get(player_handle_);
        if (player_entity == nullptr)
        {
            return;
        }

        const Rectangle player_bounds = entity_collision_bounds(*player_entity);
        const SpatialQuery candidates = spatial_grid_.query(player_bounds);

        for (const EntityHandle handle : candidates.entity_handles)
        {
            const Entity* candidate = entities_.try_get(handle);
            if (candidate == nullptr || candidate->kind != EntityKind::pickup)
            {
                continue;
            }

            if (CheckCollisionRecs(player_bounds, entity_collision_bounds(*candidate)))
            {
                current_blast_range_ = std::min<std::uint8_t>(
                    static_cast<std::uint8_t>(current_blast_range_ + 1),
                    max_bomb_blast_range_);
                destroy_entity_requests_.push_back({ handle });
            }
        }
    }

    void Application::queue_bomb_placement()
    {
        if (!frame_actions_.place_bomb)
        {
            return;
        }

        // Capture values rather than an Entity reference because the request
        // deliberately outlives this simulation phase.
        place_bomb_requests_.push_back({
            player_handle_,
            tile_centre(player().world_position)
            });
    }

    void Application::apply_bomb_placements()
    {
        for (const PlaceBombRequest& request : place_bomb_requests_)
        {
            const Entity* owner = entities_.try_get(request.owner);
            if (owner == nullptr || owner->kind != EntityKind::player
                || owner_at_bomb_capacity(request.owner))
            {
                continue;
            }

            //Reject placement on a tile already occupied by a live bomb.
            const bool tile_occupied = std::ranges::any_of(
                active_bomb_handles_,
                [this, &request](EntityHandle bomb_handle)
                {
                    const Entity* bomb = entities_.try_get(bomb_handle);
                    return bomb != nullptr
                        && Vector2Equals(tile_centre(bomb->world_position), request.world_position);//prevent placing bomb on top the stopped bomb
                });
            if (tile_occupied)
            {
                continue;
            }

            const Entity bomb{
                .kind = EntityKind::bomb,
                .world_position = request.world_position,
                .bomb_state = BombState{
                    .owner = request.owner,
                    .fuse_remaining = bomb_fuse_seconds_,
                    .blast_range = current_blast_range_
                }
            };
            const EntityHandle bomb_handle = entities_.create(bomb);

            // The store owns the bomb; these handles are synchronized, non-owning
            // views used by spatial queries and timed gameplay.
            spatial_grid_.insert(bomb_handle, entity_world_bounds(bomb));
            active_bomb_handles_.push_back(bomb_handle);
        }

        place_bomb_requests_.clear();
    }

    void Application::apply_entity_destructions()
    {
        // A moving entity may overlap several blast tiles, and several bombs may
        // reach it in one frame. Canonicalizing requests makes that multiplicity
        // explicit instead of depending on a forgiving destruction order.
        std::ranges::sort(destroy_entity_requests_, {}, &DestroyEntityRequest::entity);
        const auto duplicate_tail = std::ranges::unique(
            destroy_entity_requests_, {}, &DestroyEntityRequest::entity);
        destroy_entity_requests_.erase(duplicate_tail.begin(), duplicate_tail.end());

        for (const DestroyEntityRequest& request : destroy_entity_requests_)
        {
            const Entity* doomed = entities_.try_get(request.entity);
            if (doomed == nullptr)
            {
                continue;
            }

            // Spatial membership is derived from the live entity, so remove it
            // while the handle can still resolve to the bounds used at insertion.
            spatial_grid_.remove(request.entity, entity_world_bounds(*doomed));
            const bool destroyed = entities_.destroy(request.entity);
            assert(destroyed);
            (void)destroyed;
        }

        // These update lists are non-owning views. A single cleanup pass keeps
        // their iteration dense without teaching each destruction source about
        // every list that happens to reference an entity.
        std::erase_if(enemy_handles_, [this](EntityHandle handle)
            {
                return !entities_.contains(handle);
            });
        std::erase_if(active_bomb_handles_, [this](EntityHandle handle)
            {
                return !entities_.contains(handle);
            });

        destroy_entity_requests_.clear();
    }

    bool Application::resolve_blast_tile(
        BlastEffect& effect,
        int column,
        int row)
    {
        const Vector2 centre = tile_centre(column, row);
        effect.tile_centres.push_back(centre);

        const float tile_extent = static_cast<float>(tile_size_);
        const Rectangle tile_bounds{
            static_cast<float>(column) * tile_extent,
            static_cast<float>(row) * tile_extent,
            tile_extent,
            tile_extent
        };
        const SpatialQuery contacts = spatial_grid_.query(tile_bounds);
        bool blocked_by_crate = false;

        for (const EntityHandle handle : contacts.entity_handles)
        {
            Entity* candidate = entities_.try_get(handle);
            if (candidate == nullptr
                || !CheckCollisionRecs(tile_bounds, entity_collision_bounds(*candidate)))
            {
                continue;
            }

            switch (candidate->kind)
            {
            case EntityKind::bomb:
                if (candidate->bomb_state.has_value()
                    && !candidate->bomb_state->detonation_requested)
                {
                    BombState& state = *candidate->bomb_state;
                    state.fuse_remaining = 0.0f;
                    state.detonation_requested = true;
                    bomb_detonated_facts_.push_back({
                        handle,
                        state.owner,
                        candidate->world_position,
                        state.blast_range
                        });
                }
                break;
            case EntityKind::enemy:
                destroy_entity_requests_.push_back({ handle });
                break;
            case EntityKind::crate:
                destroy_entity_requests_.push_back({ handle });
                blocked_by_crate = true;
                break;
                // Player-hit consequences are outside the Week 6 lifetime seam.
            case EntityKind::player:
                player_hit_this_frame_ = true;
                break;
            case EntityKind::pickup:
                break;
            }
        }

        return blocked_by_crate;
    }

    void Application::append_blast_ray(
        BlastEffect& effect,
        int origin_column,
        int origin_row,
        int column_step,
        int row_step,
        std::uint8_t range)
    {
        for (int distance = 1; distance <= static_cast<int>(range); ++distance)
        {
            const int column = origin_column + column_step * distance;
            const int row = origin_row + row_step * distance;
            if (!map_.contains(column, row) || map_.at(column, row).type == TileType::wall)
            {
                break;
            }

            if (resolve_blast_tile(effect, column, row))
            {
                break;
            }
        }
    }

    void Application::update_camera(float delta_time) noexcept
    {
        (void)delta_time; // name the argument to avoid the static analyzer yelling at us. :) We'll animate the camera later.
        camera_.set_viewport_size(window_.size());
        if (const Entity* player_entity = entities_.try_get(player_handle_))
        {
            camera_.set_centre(player_entity->world_position);
        }
    }

    void Application::render()
    {
        Frame frame{ background_color_ };

        const Rectangle world_view = camera_.world_view();
        const TileRange visible_tiles = map_.tiles_overlapping(world_view, tile_size_);
        std::size_t tiles_rendered = 0;

        for (int y = visible_tiles.first_row; y < visible_tiles.past_last_row; ++y)
        {
            for (int x = visible_tiles.first_column; x < visible_tiles.past_last_column; ++x)
            {
                const Tile& tile = map_.at(x, y);
                const Color color = tile.type == TileType::wall
                    ? wall_color_
                    : floor_colors_[tile.variation % 3];

                const Vector2 tile_world_position{
                    static_cast<float>(x * tile_size_),
                    static_cast<float>(y * tile_size_)
                };
                const Vector2 tile_screen_position = camera_.world_to_screen(tile_world_position);

                DrawRectangle(
                    static_cast<int>(std::floor(tile_screen_position.x)),
                    static_cast<int>(std::floor(tile_screen_position.y)),
                    tile_size_ - 1,
                    tile_size_ - 1,
                    color);
                ++tiles_rendered;
            }
        }

        const SpatialQuery spatial_query = spatial_grid_.query(world_view);
        std::size_t exact_visibility_tests = 0;
        std::size_t visible_entities = 0;
        renderer_.clear();

        // Blast effects are short-lived presentation values, not authoritative
        // entities. Rebuilding commands here keeps their lifetime out of gameplay.
        constexpr float blast_inset = 3.0f;
        for (const BlastEffect& effect : blast_effects_)
        {
            for (const Vector2 tile_world_centre : effect.tile_centres)
            {
                Rectangle bounds{
                    tile_world_centre.x - static_cast<float>(tile_size_) / 2.0f + blast_inset,
                    tile_world_centre.y - static_cast<float>(tile_size_) / 2.0f + blast_inset,
                    static_cast<float>(tile_size_) - blast_inset * 2.0f,
                    static_cast<float>(tile_size_) - blast_inset * 2.0f
                };
                if (!CheckCollisionRecs(bounds, world_view))
                {
                    continue;
                }

                const Vector2 screen_position = camera_.world_to_screen({ bounds.x, bounds.y });
                bounds.x = screen_position.x;
                bounds.y = screen_position.y;
                renderer_.submit({
                    bounds,
                    blast_color_,
                    RenderLayer::effect,
                    tile_world_centre.y,
                    0.3f
                    });
            }
        }

        // The spatial query replaces Week 3's complete entity scan. Its result is
        // only a candidate list, so every candidate still needs an exact test.
        for (const EntityHandle entity_handle : spatial_query.entity_handles)
        {
            const Entity* visible_candidate = entities_.try_get(entity_handle);
            if (visible_candidate == nullptr)
            {
                continue;
            }

            Rectangle bounds = entity_world_bounds(*visible_candidate);
            ++exact_visibility_tests;
            if (!CheckCollisionRecs(bounds, world_view))
            {
                continue;
            }

            ++visible_entities;
            const Vector2 screen_position = camera_.world_to_screen({ bounds.x, bounds.y });
            bounds.x = screen_position.x;
            bounds.y = screen_position.y;
            const RenderLayer layer = visible_candidate->kind == EntityKind::bomb
                ? RenderLayer::ground
                : RenderLayer::world;
            Color color = entity_color(visible_candidate->kind);
            {
                if (visible_candidate->enemy_behaviour == EnemyBehaviour::pursue)
                {
                    color = pursue_enemy_color_;
                }
                else if (visible_candidate->enemy_behaviour == EnemyBehaviour::kamikaze)
                {
                    color = kamikaze_enemy_color_;
                }
            }

            renderer_.submit({
                bounds,
                color,
                layer,
                visible_candidate->world_position.y,
                entity_roundness(visible_candidate->kind)
                });
        }
        renderer_.sort();
        renderer_.execute();

        for (const EntityHandle entity_handle : spatial_query.entity_handles)
        {
            const Entity* visible_candidate = entities_.try_get(entity_handle);
            if (visible_candidate == nullptr
                || visible_candidate->kind != EntityKind::enemy
                || visible_candidate->enemy_behaviour != EnemyBehaviour::kamikaze
                || visible_candidate->kamikaze_state != KamikazeState::charging)
            {
                continue;
            }

            const Rectangle world_bounds = entity_world_bounds(*visible_candidate);
            if (!CheckCollisionRecs(world_bounds, world_view))
            {
                continue;
            }

            const Vector2 screen_top_left = camera_.world_to_screen({ world_bounds.x, world_bounds.y });
            const std::string timer_text = std::format("{:.1f}", visible_candidate->explosion_timer);
            DrawText(
                timer_text.c_str(),
                static_cast<int>(std::floor(screen_top_left.x)),
                static_cast<int>(std::floor(screen_top_left.y)) - 20,
                20,
                YELLOW);
        }

        std::string diagnostics;
        const double percent_of_entities = entities_.live_count() == 0
            ? 0.0
            : 100.0 * static_cast<double>(visible_entities) / static_cast<double>(entities_.live_count());

        // A naive collision loop would test every entity for every movement
        // attempt. Compare that full-scan count with the local broad-phase
        // candidates; this is candidate reduction, not a measured FPS gain.
        const double naive_collision_work = static_cast<double>(collision_diagnostics_.movement_attempts)
            * static_cast<double>(entities_.live_count());
        const double broad_phase_reduction = naive_collision_work == 0.0
            ? 0.0
            : 100.0 * (1.0 - static_cast<double>(collision_diagnostics_.unique_candidates) / naive_collision_work);

        DrawFPS(GetScreenWidth() - 100, 2);

        const double percent_of_world = map_.tile_count() == 0 ? 0.0 : 100.0 * static_cast<double>(tiles_rendered) / static_cast<double>(map_.tile_count());
        diagnostics = std::format(
            "tiles rendered: {} ({:.1f}% of world)", tiles_rendered, percent_of_world);
        DrawText(diagnostics.c_str(), 10, 10, 20, RAYWHITE);

        diagnostics = std::format(
            "entities: {} visible ({:.1f}% of {}) | {} visibility tests | {} commands",
            visible_entities,
            percent_of_entities,
            entities_.live_count(),
            exact_visibility_tests,
            renderer_.command_count());
        DrawText(diagnostics.c_str(), 10, 34, 20, RAYWHITE);

        diagnostics = std::format(
            "enemies updated: {} | active bombs: {} | blast effects: {}",
            collision_diagnostics_.enemy_updates,
            active_bomb_handles_.size(),
            blast_effects_.size());
        DrawText(diagnostics.c_str(), 10, 58, 20, RAYWHITE);

        diagnostics = std::format(
            "broad phase: {} candidates | {:.1f}% fewer than full scan",
            collision_diagnostics_.unique_candidates, broad_phase_reduction);
        DrawText(diagnostics.c_str(), 10, 82, 20, RAYWHITE);

        diagnostics = std::format(
            "narrow phase: {} exact tests | {} contacts",
            collision_diagnostics_.exact_tests,
            collision_diagnostics_.contacts);
        DrawText(diagnostics.c_str(), 10, 106, 20, RAYWHITE);

        diagnostics = std::format("seed: {}", config_.seed);
        DrawText(diagnostics.c_str(), 10, window_.height() - 78, 20, RAYWHITE);

        diagnostics = std::format(
            "world: {} x {} tiles | {} total", map_.width(), map_.height(), map_.tile_count());
        DrawText(diagnostics.c_str(), 10, window_.height() - 54, 20, RAYWHITE);

        diagnostics = std::format(
            "move: {}/{}/{}/{} | bomb: {} | quit: {}",
            config_.input.move_up,
            config_.input.move_down,
            config_.input.move_left,
            config_.input.move_right,
            config_.input.place_bomb,
            config_.input.quit);
        DrawText(diagnostics.c_str(), 10, window_.height() - 30, 20, LIGHTGRAY);

        const char* state_text = round_state_ == RoundState::playing ? "PLAYING"
            : (round_state_ == RoundState::won ? "WON" : "LOST");
        const Color state_color = round_state_ == RoundState::playing ? GREEN
            : (round_state_ == RoundState::won ? GOLD : RED);
        DrawText(
            std::format("state: {} | range:{}/{} | bombs:{}/{} | enemies left: {}",
                state_text,             
                current_blast_range_,
                max_bomb_blast_range_,
                active_bomb_handles_.size(),
                max_bombs_per_owner_,
                enemy_handles_.size()).c_str(), 10, 130, 24, state_color);
    }

    void Application::restart_round()
    {
        const int width = stress_mode_
            ? stress_room_width_
            : static_cast<int>(config_.tile_map_width);
        const int height = stress_mode_
            ? stress_room_height_
            : static_cast<int>(config_.tile_map_height);

        random_ = Random{ static_cast<std::uint64_t>(config_.seed) };
        map_ = make_room(width, height, random_);

        entities_ = EntityStore{};
        enemy_handles_.clear();
        active_bomb_handles_.clear();
        spatial_grid_ = SpatialGrid{
            {
                static_cast<float>(map_.width() * tile_size_),
                static_cast<float>(map_.height() * tile_size_)
            },
            spatial_cell_size_
        };

        place_bomb_requests_.clear();
        bomb_detonated_facts_.clear();
        square_blast_facts_.clear();
        destroy_entity_requests_.clear();
        blast_effects_.clear();
        frame_actions_ = {};
        collision_diagnostics_ = {};
        player_handle_ = {};
        round_state_ = RoundState::playing;
        player_hit_this_frame_ = false;
        current_blast_range_ = bomb_blast_range_;

        populate_entities();
        initialize_enemies();
        update_camera(0.0f);
    }

    void Application::populate_entities()
    {
        // Match the generation density so initial creation does not repeatedly
        // relocate slot storage. Handles remain valid even if this estimate grows.
        entities_.reserve(map_.tile_count() / 4);

        const Entity player_entity{ EntityKind::player,{ tile_size_ * 2.5f, tile_size_ * 2.5f } };
        player_handle_ = entities_.create(player_entity);
        spatial_grid_.insert(player_handle_, entity_world_bounds(player_entity));

        const Entity pickup_entity{ EntityKind::pickup, tile_centre(3, 2) };
        const EntityHandle pickup_handle = entities_.create(pickup_entity);
        spatial_grid_.insert(pickup_handle, entity_world_bounds(pickup_entity));

        for (int y = 1; y < map_.height() - 1; ++y)
        {
            for (int x = 1; x < map_.width() - 1; ++x)
            {
                if ((x == 2 && y == 2) || (x ==3 && y==2)
                    || map_.at(x, y).type != TileType::floor || !random_.coin_flip(0.25f))
                {
                    continue;
                }

                const std::uint8_t kind_roll = random_.next<20, std::uint8_t>();
                // Week 3's inert bomb markers are no longer needed: every bomb
                // now enters the world through the explicit lifetime path.
                const std::uint8_t enemy_threshold = stress_mode_ ? 19 : 16;
                if (kind_roll >= 15 && kind_roll < enemy_threshold)
                {
                    continue;
                }
                const EntityKind kind = kind_roll < 15 ? EntityKind::crate : EntityKind::enemy;
                const Vector2 world_position{
                    static_cast<float>(x * tile_size_ + tile_size_ / 2),
                    static_cast<float>(y * tile_size_ + tile_size_ / 2)
                };
                const Entity new_entity{ kind, world_position };
                const EntityHandle handle = entities_.create(new_entity);
                spatial_grid_.insert(handle, entity_world_bounds(new_entity));

                if (kind == EntityKind::enemy)
                {
                    enemy_handles_.push_back(handle);
                }
            }
        }
    }

    void Application::initialize_enemies()
    {   
        std::size_t index = 0;
        // Finish every world-generation roll before drawing runtime headings.
        // This preserves the complete Week 4 layout for the reference seed.
        for (const EntityHandle enemy_handle : enemy_handles_)
        {
            Entity& enemy = entity(enemy_handle);
            enemy.movement_heading = static_cast<CardinalDirection>(
                random_.next<4, std::uint8_t>());
            const std::size_t type_slot = index % 3;
            if (type_slot == 0)
            {
                enemy.enemy_behaviour = EnemyBehaviour::patrol;
            }
            else if (type_slot == 1)
            {
                enemy.enemy_behaviour = EnemyBehaviour::pursue;
            }
            else
            {
                enemy.enemy_behaviour = EnemyBehaviour::kamikaze;
                enemy.kamikaze_state = KamikazeState::searching;
            }

            enemy.decision_timer = enemy_decision_interval_;
            enemy.explosion_timer = 0.0f;
            ++index;
        }
    }

    Entity& Application::entity(EntityHandle handle) noexcept
    {
        Entity* resolved = entities_.try_get(handle);
        assert(resolved != nullptr);
        return *resolved;
    }

    const Entity& Application::entity(EntityHandle handle) const noexcept
    {
        const Entity* resolved = entities_.try_get(handle);
        assert(resolved != nullptr);
        return *resolved;
    }

    Entity& Application::player() noexcept
    {
        return entity(player_handle_);
    }

    const Entity& Application::player() const noexcept
    {
        return entity(player_handle_);
    }

    Rectangle Application::entity_world_bounds(const Entity& entity) const noexcept
    {
        Vector2 size{};
        switch (entity.kind)
        {
        case EntityKind::player: size = { 24.0f, 32.0f }; break;
        case EntityKind::bomb: size = { 22.0f, 22.0f }; break;
        case EntityKind::crate: size = { 36.0f, 48.0f }; break;
        case EntityKind::enemy: size = { 28.0f, 30.0f }; break;
        case EntityKind::pickup: size = { 20.0f, 20.0f }; break;
        }

        const Vector2 top_left = entity.world_position - Vector2{ size.x / 2.0f, size.y };
        return { top_left.x, top_left.y, size.x, size.y };
    }

    Rectangle Application::entity_collision_bounds(const Entity& entity) const noexcept
    {
        // Collision uses a smaller footprint around the part touching the
        // floor. The complete visual rectangle remains in the spatial grid so
        // broad-phase queries conservatively find every possible contact.
        Vector2 size{};
        switch (entity.kind)
        {
        case EntityKind::player: size = { 20.0f, 16.0f }; break;
        case EntityKind::bomb: size = { 18.0f, 12.0f }; break;
        case EntityKind::crate: size = { 32.0f, 32.0f }; break;
        case EntityKind::enemy: size = { 24.0f, 14.0f }; break;
        case EntityKind::pickup: size = { 20.0f, 20.0f }; break;
        }

        const Vector2 top_left = entity.world_position - Vector2{ size.x / 2.0f, size.y };
        return { top_left.x, top_left.y, size.x, size.y };
    }

    bool Application::entity_movement_is_blocked(
        EntityHandle moving_entity_handle,
        Vector2 proposed_position)
    {
        Entity proposed_entity = entity(moving_entity_handle);
        proposed_entity.world_position = proposed_position;

        // Room walls are a simple boundary rule in the current map. Test the
        // complete visual bounds directly before asking the grid about entities.
        const Rectangle proposed_world_bounds = entity_world_bounds(proposed_entity);
        const float floor_left = static_cast<float>(tile_size_);
        const float floor_top = static_cast<float>(tile_size_);
        const float floor_right = static_cast<float>((map_.width() - 1) * tile_size_);
        const float floor_bottom = static_cast<float>((map_.height() - 1) * tile_size_);
        const bool leaves_room = proposed_world_bounds.x < floor_left
            || proposed_world_bounds.y < floor_top
            || proposed_world_bounds.x + proposed_world_bounds.width > floor_right
            || proposed_world_bounds.y + proposed_world_bounds.height > floor_bottom;
        if (leaves_room)
        {
            ++collision_diagnostics_.boundary_blocks;
            return true;
        }

        const Rectangle proposed_collision_bounds = entity_collision_bounds(proposed_entity);

        // Broad phase: query nearby candidates using the proposed bounds.
        const SpatialQuery spatial_query = spatial_grid_.query(proposed_collision_bounds);
        ++collision_diagnostics_.spatial_queries;
        collision_diagnostics_.cells_visited += spatial_query.cells_visited;
        collision_diagnostics_.candidate_references += spatial_query.candidate_references;
        // These counters aggregate work across movers, not globally unique entities.
        collision_diagnostics_.unique_candidates += spatial_query.entity_handles.size();

        bool blocked = false;

        // Filter: remove the mover and non-solid kinds before exact testing.
        for (const EntityHandle candidate_handle : spatial_query.entity_handles)
        {
            if (candidate_handle == moving_entity_handle)
            {
                continue;
            }

            const Entity* candidate = entities_.try_get(candidate_handle);
            if (candidate == nullptr || !is_solid(candidate->kind))
            {
                continue;
            }

            if (candidate->kind == EntityKind::bomb && candidate->bomb_state.has_value())
            {
                const BombState& bomb_state = *candidate->bomb_state;
                if (bomb_state.owner_overlapping
                    && entities_.contains(bomb_state.owner)
                    && bomb_state.owner == moving_entity_handle)
                {
                    continue;
                }
            }

            // Narrow phase: exact-test the remaining solid candidate.
            ++collision_diagnostics_.exact_tests;
            if (CheckCollisionRecs(proposed_collision_bounds, entity_collision_bounds(*candidate)))
            {
                ++collision_diagnostics_.contacts;
                blocked = true;
            }
        }

        return blocked;
    }

    bool Application::is_solid(EntityKind kind) noexcept
    {
        switch (kind)
        {
        case EntityKind::crate:
        case EntityKind::bomb:
            return true;
        case EntityKind::player:
        case EntityKind::enemy:
        case EntityKind::pickup:
            return false;
        }

        return false;
    }

    Vector2 Application::cardinal_vector(CardinalDirection direction) noexcept
    {
        switch (direction)
        {
        case CardinalDirection::up: return { 0.0f, -1.0f };
        case CardinalDirection::right: return { 1.0f, 0.0f };
        case CardinalDirection::down: return { 0.0f, 1.0f };
        case CardinalDirection::left: return { -1.0f, 0.0f };
        }

        return {};
    }

    CardinalDirection Application::different_enemy_direction(CardinalDirection current_direction)
    {
        constexpr std::uint8_t direction_count = 4;
        const std::uint8_t current_value = static_cast<std::uint8_t>(current_direction);

        // Adding 1, 2, or 3 modulo four reaches every heading except the one
        // that was just blocked.
        const std::uint8_t offset = static_cast<std::uint8_t>(
            random_.next<3, std::uint8_t>() + 1);
        const std::uint8_t new_value = static_cast<std::uint8_t>(
            (current_value + offset) % direction_count);
        return static_cast<CardinalDirection>(new_value);
    }

    CardinalDirection Application::pursuit_enemy_direction(
        Vector2 enemy_position,
        CardinalDirection current_direction) const noexcept
    {
        const Entity* player_entity = entities_.try_get(player_handle_);
        if (player_entity == nullptr)
        {
            return current_direction;
        }

        const Vector2 delta = player_entity->world_position - enemy_position;
        if (delta.x == 0.0f && delta.y == 0.0f)
        {
            return current_direction;
        }

        if (std::abs(delta.x) >= std::abs(delta.y))
        {
            return delta.x > 0.0f ? CardinalDirection::right : CardinalDirection::left;
        }
        return delta.y > 0.0f ? CardinalDirection::down : CardinalDirection::up;
    }

    float Application::enemy_movement_speed(const Entity& enemy) noexcept
    {
        if (enemy.enemy_behaviour == EnemyBehaviour::kamikaze
            && enemy.kamikaze_state == KamikazeState::charging)
        {
            return kamikaze_charge_speed_;
        }
        return enemy_speed_;
    }
    bool Application::owner_at_bomb_capacity(EntityHandle owner) const noexcept
    {
        const auto bomb_count = std::ranges::count_if(active_bomb_handles_, [this, owner](EntityHandle bomb_handle)
            {
                const Entity* bomb = entities_.try_get(bomb_handle);
                return bomb != nullptr
                    && bomb->bomb_state.has_value()
                    && bomb->bomb_state->owner == owner;
            });
        return bomb_count >= max_bombs_per_owner_;
    }

    Vector2 Application::tile_centre(Vector2 world_position) noexcept
    {
        const float tile_extent = static_cast<float>(tile_size_);
        const int column = static_cast<int>(std::floor(world_position.x / tile_extent));
        const int row = static_cast<int>(std::floor(world_position.y / tile_extent));
        return tile_centre(column, row);
    }

    Vector2 Application::tile_centre(int column, int row) noexcept
    {
        const float tile_extent = static_cast<float>(tile_size_);
        return {
            static_cast<float>(column) * tile_extent + tile_extent / 2.0f,
            static_cast<float>(row) * tile_extent + tile_extent / 2.0f
        };
    }

    Color Application::entity_color(EntityKind kind) noexcept
    {
        switch (kind)
        {
        case EntityKind::player: return player_color_;
        case EntityKind::bomb: return bomb_color_;
        case EntityKind::crate: return crate_color_;
        case EntityKind::enemy: return enemy_color_;
        case EntityKind::pickup: return pickup_color_;

        }
        return MAGENTA;
    }

    float Application::entity_roundness(EntityKind kind) noexcept
    {
        return kind == EntityKind::crate ? 0.15f : 0.8f;
    }

  
    void Application::initialize_input()
    {
        input_.bind(Action::quit, { KEY_ESCAPE, KEY_Q });
        input_.bind(
            Direction::move,
            { KEY_W, KEY_UP },
            { KEY_S, KEY_DOWN },
            { KEY_A, KEY_LEFT },
            { KEY_D, KEY_RIGHT }
        );
        // TODO: once move_up, move_down, move_left, move_right and quit are
        // read from config.input the same way Input's constructor already
        // reads place_bomb, these two bind() calls can move into Input's
        // constructor too and disappear from here.
    }

    void Application::request_exit() noexcept
    {
        exit_requested_ = true;
    }

} //kotte
