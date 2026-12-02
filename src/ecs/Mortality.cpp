#include "ecs/Mortality.h"
#include "ecs/Formations.h"

#include "ecs/Events.h"

#include <algorithm>
#include <vector>

#include "core/ConfigManager.h"
#include "core/Rules.h"
#include "core/Gorynych.h"
#include "ecs/Buildings.h"
#include "ecs/Players.h"
#include "ecs/Score.h"
#include "ecs/components/Animation.h"
#include "ecs/components/Building.h"
#include "ecs/components/Combat.h"
#include "ecs/components/Garrison.h"
#include "ecs/components/Health.h"
#include "ecs/components/Identity.h"
#include "ecs/components/Mortal.h"
#include "ecs/components/Owner.h"
#include "ecs/components/Path.h"
#include "ecs/components/Resource.h"
#include "ecs/components/Selectable.h"
#include "ecs/components/Sight.h"
#include "ecs/components/Sprite.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Worker.h"

namespace ECS::Mortality {

namespace {

namespace R = Core::Rules;

// How long a unit with no dying graphic takes to die.
constexpr int32_t kDefaultDyingMs = 1000;

// The dat resource a dead unit stores as how long its body lies, in seconds.
constexpr int kCorpseDecayTime = 12;

Core::PlayerId OwnerOf(const entt::registry& registry, entt::entity e) {
    const auto* owner = registry.try_get<Components::Owner>(e);
    return owner != nullptr ? owner->player_id : Core::PLAYER_GAIA;
}

// A body of the dat's dead unit `dead_unit` at `at`, facing `heading`, in
// `colour`'s colour, by `player`'s rules: its standing graphic, whose frames
// play out over the dat's decay time as it rots, and gone after it.
void LayBody(entt::registry& registry, Components::Vector2D at, uint8_t heading, Core::PlayerId colour,
             Core::PlayerId player, int dead_unit) {
    const R::UnitRules* remains = Players::UnitOf(registry, player, dead_unit);
    // The dead unit's standing graphic, from the rules -- which carry every
    // unit, dead ones included, where the art tables only carry the living.
    const R::UnitRules* drawn = Players::UnitOf(registry, player, Players::ArtOf(registry, player, dead_unit));
    const auto art = Core::ConfigManager::Get().GetGraphic(drawn != nullptr ? drawn->standing_graphic : -1);
    if (!art.Valid()) return;
    const entt::entity body = registry.create();
    registry.emplace<Components::Transform>(body, at, at);
    Components::Sprite sprite{};
    sprite.slp_id = art.slp_id;
    sprite.is_file_sprite = true;
    sprite.frames_per_angle = std::max(1, art.frame_count);
    sprite.angles = std::max(1, art.angle_count);
    sprite.still = true;   // lies still, facing the way it fell
    sprite.width = 0;
    sprite.height = 0;
    sprite.heading = heading;
    registry.emplace<Components::Sprite>(body, sprite);
    // It lies in its owner's colour, a converted unit's new owner's.
    registry.emplace<Components::Owner>(body, colour);
    Components::Corpse corpse;
    corpse.remains = dead_unit;
    if (remains != nullptr) corpse.remaining_ms = corpse.lies_ms = DecayMs(*remains);
    registry.emplace<Components::Corpse>(body, corpse);
}

// Replaces a unit that has finished dying with its dead unit: a body, or, for
// an animal still holding food, its carcass -- the animal as it fell, the last
// frame of its dying graphic, holding the food -- until the food is gone
// (Spent).
void LayDown(entt::registry& registry, entt::entity dead) {
    const auto* identity = registry.try_get<Components::Identity>(dead);
    const auto* at = registry.try_get<Components::Transform>(dead);
    if (identity == nullptr || at == nullptr) return;
    // The body is the dead unit of the table it played by.
    const Core::PlayerId owner = Players::RulesPlayer(registry, dead);
    const R::UnitRules* rules = Players::UnitOf(registry, owner, identity->unit_id);
    if (rules == nullptr || rules->dead_unit < 0) return;
    const auto* fell = registry.try_get<Components::Sprite>(dead);
    const uint8_t heading = fell != nullptr ? fell->heading : 0;

    const auto* food = registry.try_get<Components::Resource>(dead);
    const auto art = Core::ConfigManager::Get().GetGraphic(rules->dying_graphic);
    if (food == nullptr || food->current_amount <= 0 || !art.Valid()) {
        LayBody(registry, at->position, heading, OwnerOf(registry, dead), owner, rules->dead_unit);
        return;
    }

    // An animal's food stays with its carcass, which can be gathered and rots.
    const entt::entity body = registry.create();
    registry.emplace<Components::Transform>(body, at->position, at->position);
    Components::Sprite sprite{};
    sprite.slp_id = art.slp_id;
    sprite.is_file_sprite = true;
    sprite.frames_per_angle = std::max(1, art.frame_count);
    sprite.angles = std::max(1, art.angle_count);
    sprite.current_frame = sprite.frames_per_angle - 1;
    sprite.still = true;
    sprite.width = 0;
    sprite.height = 0;
    sprite.heading = heading;
    registry.emplace<Components::Sprite>(body, sprite);
    registry.emplace<Components::Owner>(body, OwnerOf(registry, dead));
    registry.emplace<Components::Resource>(body, *food);
    registry.emplace<Components::Identity>(body, rules->dead_unit);
    registry.emplace<Components::Selectable>(body,
        Components::Selectable{.is_selected = false, .radius = 1, .priority = 0});
    Components::Corpse corpse;
    corpse.remains = rules->dead_unit;
    corpse.rot_per_second = rules->decay;
    corpse.was = identity->unit_id;
    registry.emplace<Components::Corpse>(body, corpse);
    // Whoever was after the animal goes on to the carcass.
    auto workers = registry.view<Components::Worker>();
    for (auto worker : workers) {
        auto& job = workers.get<Components::Worker>(worker);
        if (job.target_resource == dead) job.target_resource = body;
    }
}

} // namespace

int32_t DecayMs(const R::UnitRules& remains) {
    for (int i = 0; i < remains.storage_count; ++i) {
        if (remains.storage[i].resource == kCorpseDecayTime) {
            return (remains.storage[i].amount * Core::Fixed32(1000)).ToInt();
        }
    }
    return 0;
}

void Spent(entt::registry& registry, entt::entity carcass) {
    const auto* corpse = registry.try_get<Components::Corpse>(carcass);
    const auto* at = registry.try_get<Components::Transform>(carcass);
    if (corpse == nullptr || at == nullptr || corpse->was < 0) return;
    const auto* sprite = registry.try_get<Components::Sprite>(carcass);
    const Core::PlayerId owner = OwnerOf(registry, carcass);
    LayBody(registry, at->position, sprite != nullptr ? sprite->heading : 0, owner, owner, corpse->remains);
}

entt::entity PlayOnce(entt::registry& registry, int graphic, Components::Vector2D at) {
    auto& cfg = Core::ConfigManager::Get();
    const auto art = cfg.GetGraphic(graphic);
    if (!art.Valid() || art.frame_count <= 0) return entt::null;
    const entt::entity once = registry.create();
    registry.emplace<Components::Transform>(once, at, at);
    Components::Animation anim{};
    const int idle = static_cast<int>(Components::AnimState::Idle);
    anim.graphic[idle] = graphic;
    anim.slp[idle] = art.slp_id;
    anim.frames[idle] = art.frame_count;
    anim.angles[idle] = std::max(1, art.angle_count);
    anim.frame_ms[idle] = cfg.GetFrameMs(graphic, 100);
    anim.needs_apply = true;
    const int32_t lasts = anim.frames[idle] * anim.frame_ms[idle];
    registry.emplace<Components::Animation>(once, anim);
    Components::Sprite sprite{};
    sprite.width = 0;
    sprite.height = 0;
    registry.emplace<Components::Sprite>(once, std::move(sprite));
    registry.emplace<Components::Dying>(once, lasts);
    return once;
}

void Kill(entt::registry& registry, Physics::Grid& grid, entt::entity victim) {
    if (!registry.valid(victim) || registry.all_of<Components::Dying>(victim)) return;

    if (registry.all_of<Components::Building>(victim)) {
        Buildings::Destroy(registry, grid, victim);
        return;
    }
    // Its worth leaves the economy score as it starts to die (ecs/Score),
    // and it leaves its formation.
    Score::Removed(registry, victim);
    Formations::Leave(registry, victim);

    if (auto* health = registry.try_get<Components::Health>(victim)) health->current_hp = 0;
    // A transport that sinks takes those aboard down with it: a ship has no
    // door to turn them out at, as a falling building does.
    if (const auto* aboard = registry.try_get<Components::Garrison>(victim)) {
        const std::vector<entt::entity> inside = aboard->inside;
        for (entt::entity unit : inside) {
            if (registry.valid(unit)) Kill(registry, grid, unit);
        }
        registry.remove<Components::Garrison>(victim);
    }
    {
        const auto* owner = registry.try_get<Components::Owner>(victim);
        const auto* identity = registry.try_get<Components::Identity>(victim);
        const auto* at = registry.try_get<Components::Transform>(victim);
        Events::Emit(registry, {.kind = Events::Kind::Died, .subject = victim,
                                .player = owner != nullptr ? owner->player_id : Core::PLAYER_GAIA,
                                .id = identity != nullptr ? identity->unit_id : -1,
                                .at = at != nullptr ? at->position : Components::Vector2D{}});
    }
    // Out of everything at once: its place in the population given back, and
    // not something to select or order, nor that fights or works.
    if (const auto* identity = registry.try_get<Components::Identity>(victim)) {
        Players::Contribute(registry, OwnerOf(registry, victim), identity->unit_id,
                            R::StorageMode::WhileAlive, -1);
    }
    registry.remove<Components::Path, Components::Combat, Components::Worker,
                    Components::Selectable, Components::Sight>(victim);

    int32_t dying_ms = kDefaultDyingMs;
    if (const auto* anim = registry.try_get<Components::Animation>(victim)) {
        const int die = static_cast<int>(Components::AnimState::Die);
        if (anim->slp[die] >= 0 && anim->frames[die] > 0) {
            dying_ms = anim->frames[die] * anim->frame_ms[die];
        }
    }
    registry.emplace<Components::Dying>(victim, dying_ms);
}

void Update(entt::registry& registry, Physics::Grid& /*grid*/, int32_t dt_ms) {
    std::vector<entt::entity> done;
    auto dying = registry.view<Components::Dying>();
    for (auto e : dying) {
        auto& d = dying.get<Components::Dying>(e);
        d.remaining_ms -= dt_ms;
        const auto* identity = registry.try_get<Components::Identity>(e);
        if (identity != nullptr && Core::gorynych::isUnit(identity->unit_id))
          if (auto* sprite = registry.try_get<Components::Sprite>(e))
          {
            constexpr int fallMs = 4 * 160;
            sprite->lift_px = Core::gorynych::flightLift * std::max(0, d.remaining_ms) / fallMs;
          }
        if (d.remaining_ms <= 0) done.push_back(e);
    }
    for (auto e : done) {
        LayDown(registry, e);
        registry.destroy(e);
    }

    // Bodies lie their time; carcasses rot until nothing is left.
    std::vector<entt::entity> gone;
    auto bodies = registry.view<Components::Corpse>();
    for (auto e : bodies) {
        auto& corpse = bodies.get<Components::Corpse>(e);
        if (auto* food = registry.try_get<Components::Resource>(e)) {
            corpse.rot = corpse.rot +
                         corpse.rot_per_second * Core::Fixed32(dt_ms) / Core::Fixed32(1000);
            const int lost = corpse.rot.ToInt();
            if (lost > 0) {
                corpse.rot = corpse.rot - Core::Fixed32(lost);
                food->current_amount -= lost;
            }
            if (food->current_amount <= 0) gone.push_back(e);
            continue;
        }
        corpse.remaining_ms -= dt_ms;
        if (corpse.remaining_ms <= 0) gone.push_back(e);
        // A body rots through its graphic's frames over the time it lies.
        if (corpse.lies_ms > 0) {
            if (auto* sprite = registry.try_get<Components::Sprite>(e)) {
                const int64_t passed = std::max<int32_t>(0, corpse.lies_ms - corpse.remaining_ms);
                sprite->current_frame = static_cast<int>(
                    std::min<int64_t>(sprite->frames_per_angle - 1, passed * sprite->frames_per_angle / corpse.lies_ms));
            }
        }
    }
    for (auto e : gone) {
        // A carcass whose food has rotted away leaves its remains.
        Spent(registry, e);
        // A hunter still on its way to a rotted-away carcass has nothing to go to.
        auto workers = registry.view<Components::Worker>();
        for (auto worker : workers) {
            auto& job = workers.get<Components::Worker>(worker);
            if (job.target_resource == e) job.target_resource = entt::null;
        }
        registry.destroy(e);
    }
}

} // namespace ECS::Mortality
