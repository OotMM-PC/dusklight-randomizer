#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace randomizer::logic::world {
class World;
}

namespace randomizer::ootmm {

bool Active();
void StartSeedPreparation();
void UpdateSeedPreparation();
std::string PreparedHash();
void WriteCheckMap(logic::world::World* world, const std::filesystem::path& path);
bool IsTrapCheck(const char* checkName);
void SuppressFoolishItem();
bool ConsumeFoolishSuppression();

}  // namespace randomizer::ootmm
