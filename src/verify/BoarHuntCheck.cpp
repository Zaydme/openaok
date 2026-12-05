#include "verify/Harness.h"

#include <cstdio>
#include <vector>

#include "ai/Brain.h"
#include "ai/Census.h"
#include "core/GameSetup.h"
#include "ecs/Simulation.h"
#include "ecs/components/Mortal.h"
#include "ecs/components/Resource.h"
#include "ecs/components/Worker.h"

namespace Verify {

namespace {

constexpr Core::PlayerId kComputer = 2;
// An Easy computer player on Black Forest at the largest population of the
// scripts: their resign rule gives up after five minutes with fewer than ten
// villagers and ten soldiers. On this seed its first boar is in reach early.
constexpr uint32_t kSeed = 6;
constexpr int kEasy = 3;
constexpr int kPopulation = 200;
constexpr int kMinutes = 6;
// When the rule looks, and the villagers it asks for: five-percent-pop at 200.
constexpr int kResignMinute = 5;
constexpr int kResignVillagers = 10;
constexpr int kTicksPerSecond = 1000 / 16;

const AI::Brain* BrainOf(const entt::registry& reg, Core::PlayerId player) {
    const AI::Brains* brains = reg.ctx().find<AI::Brains>();
    if (brains == nullptr) return nullptr;
    for (const AI::Brain& b : brains->brains) {
        if (b.player == player) return &b;
    }
    return nullptr;
}

// Whether one of `party` works a carcass that still holds meat.
bool AtCarcass(const entt::registry& reg, const std::vector<entt::entity>& party) {
    for (entt::entity v : party) {
        if (!reg.valid(v)) continue;
        const auto* w = reg.try_get<ECS::Components::Worker>(v);
        if (w == nullptr || !reg.valid(w->target_resource) ||
            !reg.all_of<ECS::Components::Corpse>(w->target_resource)) {
            continue;
        }
        const auto* meat = reg.try_get<ECS::Components::Resource>(w->target_resource);
        if (meat != nullptr && meat->current_amount > 0) return true;
    }
    return false;
}

} // namespace

// A computer player's hunters cut the boar they killed before it sends them,
// or others, after another one: a party sent on while its carcass still holds
// meat brings home none of it, and the walks after boar after boar starve the
// town. Played as a person would meet it, an Easy computer on Black Forest at
// 200 population, the opponent idle: it hunts and cuts at least one boar, and
// at five minutes it has the ten villagers its scripts' resign rule asks of
// it, and it is still playing a minute later.
bool CheckBoarHunt() {
    Core::GameSetup setup = Core::DefaultSetup();
    setup.players[kComputer].computer = true;
    setup.difficulty = kEasy;
    setup.population_limit = kPopulation;
    setup.map_script = "Black Forest";
    setup.seed = kSeed;
    ECS::Simulation sim;
    sim.Init(setup);
    auto& reg = sim.GetRegistry();

    const char* verdict = nullptr;
    entt::entity hunted = entt::null;
    std::vector<entt::entity> party;
    int hunts = 0;
    bool cut = false;
    int villagers_at_resign = -1;
    for (int second = 1; second <= kMinutes * 60 && verdict == nullptr; ++second) {
        for (int t = 0; t < kTicksPerSecond; ++t) sim.Update(16);
        const AI::Brain* brain = BrainOf(reg, kComputer);
        if (brain == nullptr) {
            verdict = "no computer player";
            break;
        }
        if (brain->boar != entt::null && brain->boar != hunted) {
            if (AtCarcass(reg, party)) verdict = "a computer player sent hunters after a boar before cutting the last";
            hunted = brain->boar;
            party = brain->hunters;
            ++hunts;
        }
        if (hunted != entt::null && brain->boar == hunted && AtCarcass(reg, party)) cut = true;
        if (second == kResignMinute * 60) {
            villagers_at_resign = static_cast<int>(AI::Take(reg, kComputer).villagers.size());
        }
    }
    if (verdict == nullptr && hunts == 0) verdict = "the computer player hunted no boar";
    else if (verdict == nullptr && !cut) verdict = "the computer player cut no boar it killed";
    else if (verdict == nullptr && villagers_at_resign < kResignVillagers) verdict = "the computer player had too few villagers at five minutes";
    else if (verdict == nullptr && AI::Take(reg, kComputer).villagers.empty()) verdict = "the computer player resigned";
    std::printf("boarhunt=%s hunts=%d villagers=%d\n", verdict == nullptr ? "ok" : verdict, hunts, villagers_at_resign);
    return verdict == nullptr;
}

} // namespace Verify
