#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

struct ItemCheckResolution;

namespace randomizer::logic::world {
class World;
}

namespace randomizer::ootmm {

inline constexpr uint8_t kCarrierItem = 0xDD;

bool Active();
void StartSeedPreparation();
void UpdateSeedPreparation();
std::string PreparedHash();
void WriteCheckMap(logic::world::World* world, const std::filesystem::path& path);
bool IsTrapCheck(const char* checkName);
void SuppressFoolishItem();
bool ConsumeFoolishSuppression();
bool ResolveForeign(const char* checkName, bool committing, ItemCheckResolution* outResult);
std::optional<uint8_t> QueuedGrantItem(const char* checkName, uint8_t vanillaItem);
bool ActivateForeignItems();
void DeactivateForeignItems();
std::optional<std::string> ExportItemModels(const std::filesystem::path& dir);

}  // namespace randomizer::ootmm
