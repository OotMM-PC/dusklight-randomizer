#include "mods/service.hpp"
#include "mods/svc/log.h"

#include "item.hpp"
#include "ootmm.hpp"
#include "session.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>

DEFINE_MOD();
IMPORT_SERVICE(HostService, svc_host);
IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);
IMPORT_SERVICE(UiService, svc_ui);
IMPORT_SERVICE(ResourceService, svc_res);
IMPORT_SERVICE(ConfigService, svc_config);
IMPORT_SERVICE(SaveService, svc_save);
IMPORT_SERVICE(StageService, svc_stage);
IMPORT_SERVICE(ItemService, svc_item);
IMPORT_SERVICE(FlowService, svc_flow);
IMPORT_SERVICE(MessageService, svc_message);
IMPORT_SERVICE(GameModeService, svc_game_mode);
IMPORT_SERVICE(TextureService, svc_texture);
IMPORT_SERVICE(FileService, svc_file);

static bool g_exportOnly = false;

extern "C" {

MOD_EXPORT ModResult mod_initialize(ModError* error) {
#ifdef _WIN32
    const wchar_t* exportDir = _wgetenv(L"OOTMM_TP_ITEM_EXPORT");
#else
    const char* exportDir = std::getenv("OOTMM_TP_ITEM_EXPORT");
#endif
    if (exportDir != nullptr && exportDir[0] != 0) {
        g_exportOnly = true;
        const std::filesystem::path dir(exportDir);
        const auto failure = randomizer::ootmm::ExportItemModels(dir);
        if (failure) {
            std::ofstream(dir / "error.txt", std::ios::binary | std::ios::trunc) << *failure;
        }
        return MOD_OK;
    }
     ModResult result = randomizer::session::initialize({
        mod_ctx,
        svc_host,
        svc_log,
        svc_hook,
        svc_ui,
        svc_res,
        svc_config,
        svc_save,
        svc_stage,
        svc_item,
        svc_flow,
        svc_message,
        svc_game_mode,
        svc_texture,
        svc_file,
    });
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to initialize session");
    }

    svc_log->info(mod_ctx, "randomizer " FULL_RANDOMIZER_VERSION " initialized");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    // we register update function with game mode service, so no need to do anything here
    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    if (g_exportOnly) {
        g_exportOnly = false;
        return MOD_OK;
    }
    randomizer::session::shutdown();
    svc_log->info(mod_ctx, "randomizer unloaded");
    return MOD_OK;
}
}
