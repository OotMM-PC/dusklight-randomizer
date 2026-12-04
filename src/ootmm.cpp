#include "ootmm.hpp"

#include "item.hpp"
#include "paths.hpp"
#include "randomizer_context.hpp"
#include "session.hpp"
#include "stages.h"
#include "tools.h"

#include "../generator/logic/world.hpp"
#include "../generator/seedgen/config.hpp"
#include "../generator/utility/path.hpp"
#include "../generator/utility/text.hpp"
#include "../generator/utility/yaml.hpp"

#include <mods/svc/flow.hpp>
#include <mods/svc/item.h>
#include <mods/svc/log.hpp>

#include "d/d_com_inf_game.h"
#include "dolphin/dvd.h"

#include <nlohmann/json.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace randomizer::ootmm {
namespace {

constexpr const char* kCheckMapName = "ootmm-checks.json";
constexpr const char* kErrorName = "ootmm-seed-error.txt";
constexpr const char* kPendingName = "ootmm-seed-pending";
constexpr const char* kForeignKey = "OoTMM Foreign";
constexpr std::string_view kQueuedGrantPrefix = "ootmm_item:";
constexpr uint16_t kCarrierMessage = kCarrierItem + 0x65;

struct ForeignItem {
    uint8_t model = 0;
    std::string text;
    std::string arc;
    int16_t bmd = -1;
    int16_t btp = 0;
    int8_t archiveState = 0;
    std::string worldArc;
    int16_t worldBmd = -1;
    int16_t worldBtp = 0;
    int8_t worldArchiveState = 0;
    uint8_t worldModel = 0;
    uint8_t fanfare = kCarrierItem;
    bool fast = false;
    std::vector<uint8_t> icon;
    std::array<std::vector<uint8_t>, 7> encoded;
};

enum class State {
    Idle,
    Pending,
    NeedsGeneration,
    Ready,
    Failed,
};

State s_state = State::Idle;
std::string s_hash;
std::filesystem::path s_plandoPath;

std::unordered_map<std::string, std::string> s_checkLocations;
std::unordered_map<std::string, ForeignItem> s_foreign;
const ForeignItem* s_currentForeign = nullptr;
std::vector<mods::flow::MessageOverride> s_foreignOverrides;

std::string stage_name(const YAML::Node& node, const char* key) {
    const int stage = node[key].as<int>();
    if (stage < 0 || stage >= static_cast<int>(std::size(allStages))) {
        throw std::runtime_error("Stage index " + std::to_string(stage) + " is out of range");
    }
    return allStages[stage];
}

std::string ook_wildcard() {
    return std::string("freestanding:") + allStages[Ook] + ":*";
}

template <typename Fn>
void for_each_entry(const YAML::Node& metadata, const char* key, Fn&& fn) {
    if (const auto entries = metadata[key]) {
        for (const auto& node : entries) {
            fn(node);
        }
    }
}

std::unordered_map<std::string, std::string> collect_check_names(logic::world::World* world) {
    std::unordered_map<std::string, std::string> result;
    for (const auto& location : world->GetAllLocations()) {
        const auto& metadata = location->GetMetadata();
        const std::string name = location->GetName();
        auto add = [&](std::string checkName) {
            const auto [it, inserted] = result.emplace(std::move(checkName), name);
            if (!inserted && it->second != name) {
                throw std::runtime_error("Check " + it->first + " belongs to both " + it->second + " and " + name);
            }
        };
        if (!metadata.IsMap()) {
            continue;
        }
        for_each_entry(metadata, "Chest", [&](const YAML::Node& node) {
            add("chest:" + stage_name(node, "Stage") + ":" + std::to_string(node["Tbox Id"].as<int>()));
        });
        for_each_entry(metadata, "Poe", [&](const YAML::Node& node) {
            add("poe:" + stage_name(node, "Stage") + ":" + std::to_string(node["Flag"].as<int>()));
        });
        for_each_entry(metadata, "Freestanding Item", [&](const YAML::Node& node) {
            const int flag = node["Flag"].as<int>();
            add("freestanding:" + stage_name(node, "Stage") + ":" + std::to_string(flag));
            if (flag == 0x9F) {
                add("boss:" + stage_name(node, "Stage"));
            }
        });
        for_each_entry(metadata, "Bug Reward", [&](const YAML::Node& node) {
            add("bug:" + std::to_string(node["Item Id"].as<int>()));
        });
        for_each_entry(metadata, "Sky Character", [&](const YAML::Node& node) {
            add("sky:" + stage_name(node, "Stage") + ":" + std::to_string(node["Room"].as<int>()));
        });
        for_each_entry(metadata, "Golden Wolf", [&](const YAML::Node& node) {
            add("golden_wolf:" + std::to_string(node["Flag"].as<int>()));
        });
        for_each_entry(metadata, "Shop", [&](const YAML::Node& node) {
            add("shop:" + stage_name(node, "Stage") + ":" + std::to_string(node["Room"].as<int>()) + ":" +
                std::to_string(node["Item"].as<int>()));
        });
        for_each_entry(metadata, "Name Lookup", [&](const YAML::Node& node) {
            add(nameLookupOverride(node.as<std::string>()));
        });
        if (name == "Forest Temple Gale Boomerang") {
            add(ook_wildcard());
        }
    }
    return result;
}

const std::string* find_location(const char* checkName) {
    if (checkName == nullptr) {
        return nullptr;
    }
    if (const auto it = s_checkLocations.find(checkName); it != s_checkLocations.end()) {
        return &it->second;
    }
    const std::string prefix = std::string("freestanding:") + allStages[Ook] + ":";
    if (std::strncmp(checkName, prefix.c_str(), prefix.size()) == 0) {
        if (const auto it = s_checkLocations.find(ook_wildcard()); it != s_checkLocations.end()) {
            return &it->second;
        }
    }
    return nullptr;
}

void load_check_map(const std::filesystem::path& path) {
    s_checkLocations.clear();
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        throw std::runtime_error("Could not open " + Utility::toUtf8String(path));
    }
    const nlohmann::json map = nlohmann::json::parse(file);
    for (const auto& [checkName, location] : map.items()) {
        s_checkLocations.emplace(checkName, location.get<std::string>());
    }
}

void write_marker(const std::filesystem::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << text << '\n';
    if (!file) {
        mods::log::error("could not write {}", Utility::toUtf8String(path));
    }
}

constexpr size_t kIconBufferSize = 0xC00;
constexpr size_t kIconHeaderSize = 0x20;
constexpr uint8_t kIconFormatC8 = 9;
constexpr uint8_t kIconScalePercent = 100;

std::vector<uint8_t> read_icon(const std::string& path) {
    const auto file = Utility::fromUtf8String(path);
    std::ifstream stream(file, std::ios::binary);
    if (!stream.is_open()) {
        throw std::runtime_error("Could not open the foreign item icon " + path);
    }
    std::vector<uint8_t> icon{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    if (icon.size() < kIconHeaderSize || icon.size() > kIconBufferSize || icon[0] != kIconFormatC8) {
        throw std::runtime_error("The foreign item icon " + path + " is invalid");
    }
    return icon;
}

int16_t read_resource_index(const YAML::Node& node, const std::string& arc) {
    const int index = node.as<int>();
    if (index < 0 || index > 0x7FFF) {
        throw std::runtime_error("Foreign item model archive " + arc + " is invalid");
    }
    return static_cast<int16_t>(index);
}

void read_model_archive(const YAML::Node& node, const std::string& prefix, std::string& arc, int16_t& bmd, int16_t& btp) {
    if (!node[prefix + "Arc"]) {
        return;
    }
    arc = node[prefix + "Arc"].as<std::string>();
    if (arc.empty() || arc.size() > 10) {
        throw std::runtime_error("Foreign item model archive " + arc + " is invalid");
    }
    bmd = read_resource_index(node[prefix + "Bmd"], arc);
    btp = read_resource_index(node[prefix + "Btp"], arc);
}

void load_foreign(const std::filesystem::path& plandoPath) {
    s_foreign.clear();
    s_currentForeign = nullptr;
    const auto plando = LoadYAML(plandoPath);
    for (const auto& node : plando[kForeignKey]) {
        const int model = node.second["Model"].as<int>();
        if (model <= 0 || model > 0xFF) {
            throw std::runtime_error("Foreign item model " + std::to_string(model) + " is out of range");
        }
        ForeignItem item;
        item.model = static_cast<uint8_t>(model);
        item.text = node.second["Text"].as<std::string>();
        item.fast = node.second["Fast"] && node.second["Fast"].as<bool>();
        if (node.second["Icon"]) {
            item.icon = read_icon(node.second["Icon"].as<std::string>());
        }
        read_model_archive(node.second, "", item.arc, item.bmd, item.btp);
        read_model_archive(node.second, "World", item.worldArc, item.worldBmd, item.worldBtp);
        if (node.second["WorldModel"]) {
            const int worldModel = node.second["WorldModel"].as<int>();
            if (worldModel <= 0 || worldModel > 0xFF) {
                throw std::runtime_error("Foreign item world model " + std::to_string(worldModel) + " is out of range");
            }
            item.worldModel = static_cast<uint8_t>(worldModel);
        }
        if (node.second["Fanfare"]) {
            const int fanfare = node.second["Fanfare"].as<int>();
            if (fanfare <= 0 || fanfare >= 0xFF) {
                throw std::runtime_error("Foreign item fanfare " + std::to_string(fanfare) + " is out of range");
            }
            item.fanfare = static_cast<uint8_t>(fanfare);
        }
        s_foreign.emplace(node.first.as<std::string>(), std::move(item));
    }
}

std::vector<uint8_t> encode_item_text(const std::string& text, Text::Language language) {
    std::string encoded = language == Text::JAPANESE ? UTF8ToShiftJIS(text) : UTF8ToCP1252(text);
    breakLines(encoded, Text::MAX_LINE_WIDTH_ITEM_TEXTBOX, language);
    applyMessageCodes(encoded);
    std::vector<uint8_t> bytes{encoded.begin(), encoded.end()};
    bytes.push_back(0);
    return bytes;
}

bool foreign_message(ModContext*, const MessageOverrideContext* message, MessageTextData* outText, void*) {
    if (message == nullptr || outText == nullptr || s_currentForeign == nullptr ||
        message->language >= s_currentForeign->encoded.size())
    {
        return false;
    }
    const auto& text = s_currentForeign->encoded[message->language];
    if (text.empty()) {
        return false;
    }
    outText->text = text.data();
    outText->text_size = text.size();
    return true;
}

std::optional<std::string> read_seed_identity(const std::filesystem::path& dir) {
    seedgen::config::Config config;
    try {
        config.LoadFromFile(dir / "settings.yaml", dir / "preferences.yaml", false, false);
        config.SetPermalink(config.GetPermalink());
        if (seedgen::config::SeedRNG(config, true, false) != 0) {
            return "could not read the OoTMM placements at " + Utility::toUtf8String(config.GetPlandomizerPath());
        }
    } catch (const std::exception& e) {
        return std::string("could not read the OoTMM seed settings: ") + e.what();
    }
    s_hash = config.GetHash();
    s_plandoPath = config.GetPlandomizerPath();
    return std::nullopt;
}

bool seed_cached(const std::filesystem::path& seedDir) {
    std::error_code ec;
    return std::filesystem::exists(seedDir / "seed.dat", ec) && std::filesystem::exists(seedDir / kCheckMapName, ec);
}

std::optional<std::string> finish_seed(const std::filesystem::path& dir, const std::filesystem::path& seedDir) {
    try {
        load_check_map(seedDir / kCheckMapName);
        load_foreign(s_plandoPath);
    } catch (const std::exception& e) {
        return std::string("could not load the OoTMM check map: ") + e.what();
    }
    std::error_code copyError;
    std::filesystem::copy_file(seedDir / kCheckMapName, dir / kCheckMapName,
        std::filesystem::copy_options::overwrite_existing, copyError);
    if (copyError) {
        return "could not publish the OoTMM check map: " + copyError.message();
    }
    return std::nullopt;
}

constexpr std::pair<const char*, const char*> kExportedRooms[] = {
    {"/res/Stage/F_SP104/R01_00.arc", "F_SP104_R01_00.arc"},
};

constexpr const char* kExportedChests[] = {"Dalways", "BoxC"};

bool read_disc_file(const std::string& path, std::vector<uint8_t>& data) {
    DVDFileInfo info{};
    if (!DVDOpen(path.c_str(), &info)) {
        return false;
    }
    data.resize(info.length);
    const s32 read = info.length == 0 ? 0 : DVDReadPrio(&info, data.data(), static_cast<s32>(info.length), 0, 2);
    DVDClose(&info);
    return info.length != 0 && read == static_cast<s32>(info.length);
}

bool write_export(const std::filesystem::path& path, const std::vector<uint8_t>& data) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    file.close();
    return static_cast<bool>(file);
}

}  // namespace

std::optional<std::string> ExportItemModels(const std::filesystem::path& dir) {
    std::error_code error;
    for (const char* folder : {"arc", "stage"}) {
        std::filesystem::create_directories(dir / folder, error);
        if (error) {
            return "could not create " + Utility::toUtf8String(dir / folder) + ": " + error.message();
        }
    }
    const auto resources = item::item_resources();
    nlohmann::json items = nlohmann::json::array();
    std::set<std::string> exported;
    std::set<std::string> missing;
    std::vector<uint8_t> data;
    for (size_t no = 0; no < resources.size(); ++no) {
        const dItem_itemResource& resource = resources[no];
        if (resource.mArcName == nullptr || resource.mArcName[0] == '\0' || resource.mBmdName < 0) {
            continue;
        }
        const std::string arc = resource.mArcName;
        if (missing.contains(arc)) {
            continue;
        }
        if (!exported.contains(arc)) {
            if (!read_disc_file("/res/Object/" + arc + ".arc", data)) {
                missing.insert(arc);
                continue;
            }
            if (!write_export(dir / "arc" / (arc + ".arc"), data)) {
                return "could not write " + arc + ".arc";
            }
            exported.insert(arc);
        }
        items.push_back({{"no", no},
                         {"arc", arc},
                         {"bmd", resource.mBmdName},
                         {"btk", resource.mBtkName},
                         {"bck", resource.mBckName},
                         {"brk", resource.mBrkName},
                         {"btp", resource.mBtpName},
                         {"tevFrm", resource.mTevFrm},
                         {"btpFrm", resource.mBtpFrm}});
    }
    nlohmann::json chests = nlohmann::json::array();
    for (const char* arc : kExportedChests) {
        if (!read_disc_file(std::string("/res/Object/") + arc + ".arc", data)) {
            return std::string("could not read ") + arc + ".arc";
        }
        if (!write_export(dir / "arc" / (std::string(arc) + ".arc"), data)) {
            return std::string("could not write ") + arc + ".arc";
        }
        chests.push_back(arc);
    }
    nlohmann::json stages = nlohmann::json::array();
    for (const auto& [disc, name] : kExportedRooms) {
        if (!read_disc_file(disc, data)) {
            return std::string("could not read ") + disc;
        }
        if (!write_export(dir / "stage" / name, data)) {
            return std::string("could not write ") + name;
        }
        stages.push_back(name);
    }
    std::ofstream manifest(dir / "items.json", std::ios::binary | std::ios::trunc);
    manifest << nlohmann::json{{"items", items}, {"chests", chests}, {"stages", stages}, {"missing", missing}}.dump(1) << '\n';
    manifest.close();
    if (!manifest) {
        return "could not write " + Utility::toUtf8String(dir / "items.json");
    }
    return std::nullopt;
}

bool Active() {
    const char* value = std::getenv("OOTMM_TP_DATA");
    return value != nullptr && *value != '\0';
}

void WriteCheckMap(logic::world::World* world, const std::filesystem::path& path) {
    nlohmann::json map = nlohmann::json::object();
    for (const auto& [checkName, location] : collect_check_names(world)) {
        map[checkName] = location;
    }
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << map.dump() << '\n';
    if (!file) {
        throw std::runtime_error("Could not write " + Utility::toUtf8String(path));
    }
}

void StartSeedPreparation() {
    if (s_state == State::Idle) {
        s_state = State::Pending;
    }
}

void UpdateSeedPreparation() {
    if (s_state != State::Pending && s_state != State::NeedsGeneration) {
        return;
    }
    const auto dir = paths::GetRandomizerPath();
    std::optional<std::string> error;
    if (s_state == State::Pending) {
        write_marker(dir / kPendingName, "preparing");
        error = read_seed_identity(dir);
        if (!error) {
            s_state = State::NeedsGeneration;
        }
    }
    const auto seedDir = dir / "seeds" / s_hash;
    if (!error && !seed_cached(seedDir)) {
        if (dComIfGp_getFontArchive() == nullptr || !session::preloadFinished()) {
            return;
        }
        if (auto generationError = GenerateExternalSeed(s_hash, seedDir / kCheckMapName)) {
            error = "could not build the Twilight Princess seed: " + *generationError;
        }
    }
    if (!error) {
        error = finish_seed(dir, seedDir);
    }
    std::error_code ec;
    if (error) {
        mods::log::error("{}", *error);
        write_marker(dir / kErrorName, *error);
        std::filesystem::remove(dir / kPendingName, ec);
        s_state = State::Failed;
        return;
    }
    std::filesystem::remove(dir / kPendingName, ec);
    s_state = State::Ready;
}

std::string PreparedHash() {
    return s_state == State::Ready ? s_hash : std::string{};
}

bool has_model_archive(const std::string& arc, int8_t& state) {
    if (arc.empty()) {
        return false;
    }
    if (state == 0) {
        DVDFileInfo info{};
        const std::string path = "/res/Object/" + arc + ".arc";
        if (DVDOpen(path.c_str(), &info)) {
            DVDClose(&info);
            state = 1;
        } else {
            state = -1;
            mods::log::error("the item model archive {} is not loaded; showing a stand-in", arc);
        }
    }
    return state > 0;
}

void set_display_archive(ItemCheckResolution* outResult, const std::string& arc, int16_t bmd, int16_t btp) {
    std::snprintf(outResult->display_arc, sizeof(outResult->display_arc), "%s", arc.c_str());
    outResult->display_bmd = bmd;
    outResult->display_btp = btp;
}

bool ResolveForeign(const char* checkName, bool committing, ItemCheckResolution* outResult) {
    if (s_state != State::Ready) {
        return false;
    }
    const auto* location = find_location(checkName);
    if (location == nullptr) {
        return false;
    }
    const auto it = s_foreign.find(*location);
    if (it == s_foreign.end()) {
        return false;
    }
    ForeignItem& item = it->second;
    const bool hasModel = has_model_archive(item.arc, item.archiveState);
    outResult->item = kCarrierItem;
    outResult->display_item = item.model;
    outResult->fast = item.fast;
    if (committing) {
        s_currentForeign = &item;
        if (hasModel) {
            set_display_archive(outResult, item.arc, item.bmd, item.btp);
            item::show_item_model(kCarrierItem, item.model, item.arc.c_str(), item.bmd, item.btp);
            outResult->display_item = kCarrierItem;
        } else {
            item::show_item_as(kCarrierItem, item.model);
        }
        if (!item.icon.empty()) {
            item::set_texture_scale(kCarrierItem, kIconScalePercent);
        }
        return true;
    }
    if (has_model_archive(item.worldArc, item.worldArchiveState)) {
        set_display_archive(outResult, item.worldArc, item.worldBmd, item.worldBtp);
    } else if (item.worldModel != 0) {
        outResult->display_item = item.worldModel;
    } else if (item.worldArc.empty() && hasModel) {
        set_display_archive(outResult, item.arc, item.bmd, item.btp);
    }
    return true;
}

bool CopyForeignIcon(uint8_t itemNo, void* buffer) {
    if (itemNo != kCarrierItem || s_currentForeign == nullptr || s_currentForeign->icon.empty()) {
        return false;
    }
    std::memcpy(buffer, s_currentForeign->icon.data(), s_currentForeign->icon.size());
    return true;
}

int FanfareItem(int itemNo) {
    return itemNo == kCarrierItem && s_currentForeign != nullptr ? s_currentForeign->fanfare : itemNo;
}

std::optional<uint8_t> QueuedGrantItem(const char* checkName, uint8_t vanillaItem) {
    if (checkName == nullptr || std::strncmp(checkName, kQueuedGrantPrefix.data(), kQueuedGrantPrefix.size()) != 0) {
        return std::nullopt;
    }
    return vanillaItem;
}

bool ActivateForeignItems() {
    s_foreignOverrides.clear();
    s_currentForeign = nullptr;
    if (s_foreign.empty()) {
        return true;
    }
    for (auto& [location, item] : s_foreign) {
        for (const auto language : supportedLanguages) {
            item.encoded.at(language) = encode_item_text(item.text, language);
        }
    }
    for (const auto language : supportedLanguages) {
        auto message = mods::flow::override_message_fn(
            0, kCarrierMessage, static_cast<MessageLanguage>(language), foreign_message);
        if (!message) {
            mods::log::error("could not override the cross-game item text");
            s_foreignOverrides.clear();
            return false;
        }
        s_foreignOverrides.push_back(std::move(message));
    }
    return true;
}

void DeactivateForeignItems() {
    s_foreignOverrides.clear();
    s_currentForeign = nullptr;
}

}  // namespace randomizer::ootmm
