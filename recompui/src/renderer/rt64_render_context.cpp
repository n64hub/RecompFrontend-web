#include <memory>
#include <cstring>
#include <variant>
#include <algorithm>

#include "hle/rt64_application.h"
#include "rt64_render_hooks.h"
#include "overloaded.h"

#include "ultramodern/ultramodern.hpp"
#include "ultramodern/config.hpp"

#include "renderer.h"
#include "recompui/recompui.h"
#include "recompui/config.h"
#include "util/file.h"
#include "concurrentqueue.h"
#include <atomic>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "xxHash/xxh3.h"

using namespace recompui;

static RT64::UserConfiguration::Antialiasing device_max_msaa = RT64::UserConfiguration::Antialiasing::None;
static bool sample_positions_supported = false;
static bool high_precision_fb_enabled = false;
static bool render_to_ram = true;
static bool render_to_ram_late = false;
static bool render_to_ram_late_depth_only = false;
// Set by a game's option on the UI's thread, read before each display list on the renderer's.
static std::atomic<bool> newest_frame_first = false;
// Set by a game's fast-forward on the VI's thread, read before each display list on the renderer's.
static std::atomic<uint32_t> game_speed = 1;
static std::atomic<float> console_grain = 0.0f;
// Set by the Graphics tab on the UI's thread, read before each display list on the renderer's.
static std::atomic<bool> texture_lod_scale = true;
static std::atomic<bool> texture_filter_point = false;

static uint8_t DMEM[0x1000];
static uint8_t IMEM[0x1000];

struct TexturePackEnableAction {
    std::string mod_id;
};

struct TexturePackDisableAction {
    std::string mod_id;
};

struct TexturePackSecondaryEnableAction {
    std::string mod_id;
};

struct TexturePackSecondaryDisableAction {
    std::string mod_id;
};

struct TexturePackUpdateAction {
};

using TexturePackAction = std::variant<TexturePackEnableAction, TexturePackDisableAction, TexturePackSecondaryEnableAction, TexturePackSecondaryDisableAction, TexturePackUpdateAction>;

static moodycamel::ConcurrentQueue<TexturePackAction> texture_pack_action_queue;

unsigned int MI_INTR_REG = 0;

unsigned int DPC_START_REG = 0;
unsigned int DPC_END_REG = 0;
unsigned int DPC_CURRENT_REG = 0;
unsigned int DPC_STATUS_REG = 0;
unsigned int DPC_CLOCK_REG = 0;
unsigned int DPC_BUFBUSY_REG = 0;
unsigned int DPC_PIPEBUSY_REG = 0;
unsigned int DPC_TMEM_REG = 0;

void dummy_check_interrupts() {}

#if defined(__EMSCRIPTEN__)
// With render to RAM off or its late copy, RT64 tells the game the RDP is done before it records and submits a list's
// workload, so the game goes on meanwhile (ultramodern::renderer::rdp_done), once a game's task: never for a list RT64
// draws by itself (a pipeline warm-up, a dummy workload).
static bool sending_game_dl = false;

static void rdp_done() {
    if (sending_game_dl) {
        sending_game_dl = false;
        ultramodern::renderer::rdp_done();
    }
}
#endif

RT64::UserConfiguration::Antialiasing compute_max_supported_aa(plume::RenderSampleCounts bits) {
    if (bits & plume::RenderSampleCount::Bits::COUNT_2) {
        if (bits & plume::RenderSampleCount::Bits::COUNT_4) {
            if (bits & plume::RenderSampleCount::Bits::COUNT_8) {
                return RT64::UserConfiguration::Antialiasing::MSAA8X;
            }
            return RT64::UserConfiguration::Antialiasing::MSAA4X;
        }
        return RT64::UserConfiguration::Antialiasing::MSAA2X;
    };
    return RT64::UserConfiguration::Antialiasing::None;
}

RT64::UserConfiguration::AspectRatio to_rt64(ultramodern::renderer::AspectRatio option) {
    switch (option) {
        case ultramodern::renderer::AspectRatio::Original:
            return RT64::UserConfiguration::AspectRatio::Original;
        case ultramodern::renderer::AspectRatio::Expand:
            return RT64::UserConfiguration::AspectRatio::Expand;
        case ultramodern::renderer::AspectRatio::Manual:
            return RT64::UserConfiguration::AspectRatio::Manual;
        case ultramodern::renderer::AspectRatio::OptionCount:
            return RT64::UserConfiguration::AspectRatio::OptionCount;
    }
}

RT64::UserConfiguration::Antialiasing to_rt64(ultramodern::renderer::Antialiasing option) {
    switch (option) {
        case ultramodern::renderer::Antialiasing::None:
            return RT64::UserConfiguration::Antialiasing::None;
        case ultramodern::renderer::Antialiasing::MSAA2X:
            return RT64::UserConfiguration::Antialiasing::MSAA2X;
        case ultramodern::renderer::Antialiasing::MSAA4X:
            return RT64::UserConfiguration::Antialiasing::MSAA4X;
        case ultramodern::renderer::Antialiasing::MSAA8X:
            return RT64::UserConfiguration::Antialiasing::MSAA8X;
        case ultramodern::renderer::Antialiasing::OptionCount:
            return RT64::UserConfiguration::Antialiasing::OptionCount;
    }
}

RT64::UserConfiguration::RefreshRate to_rt64(ultramodern::renderer::RefreshRate option) {
    switch (option) {
        case ultramodern::renderer::RefreshRate::Original:
            return RT64::UserConfiguration::RefreshRate::Original;
        case ultramodern::renderer::RefreshRate::Display:
            return RT64::UserConfiguration::RefreshRate::Display;
        case ultramodern::renderer::RefreshRate::Manual:
            return RT64::UserConfiguration::RefreshRate::Manual;
        case ultramodern::renderer::RefreshRate::OptionCount:
            return RT64::UserConfiguration::RefreshRate::OptionCount;
    }
}

RT64::UserConfiguration::InternalColorFormat to_rt64(ultramodern::renderer::HighPrecisionFramebuffer option) {
    switch (option) {
        case ultramodern::renderer::HighPrecisionFramebuffer::Off:
            return RT64::UserConfiguration::InternalColorFormat::Standard;
        case ultramodern::renderer::HighPrecisionFramebuffer::On:
            return RT64::UserConfiguration::InternalColorFormat::High;
        case ultramodern::renderer::HighPrecisionFramebuffer::Auto:
            return RT64::UserConfiguration::InternalColorFormat::Automatic;
        case ultramodern::renderer::HighPrecisionFramebuffer::OptionCount:
            return RT64::UserConfiguration::InternalColorFormat::OptionCount;
    }
}

RT64::EnhancementConfiguration::Presentation::Mode to_rt64(ultramodern::renderer::PresentationMode mode) {
    switch (mode) {
        case ultramodern::renderer::PresentationMode::Console:
            return RT64::EnhancementConfiguration::Presentation::Mode::Console;
        case ultramodern::renderer::PresentationMode::SkipBuffering:
            return RT64::EnhancementConfiguration::Presentation::Mode::SkipBuffering;
        case ultramodern::renderer::PresentationMode::PresentEarly:
            return RT64::EnhancementConfiguration::Presentation::Mode::PresentEarly;
    }
}

void set_application_user_config(RT64::Application* application, const ultramodern::renderer::GraphicsConfig& config) {
    switch (config.res_option) {
        default:
        case ultramodern::renderer::Resolution::Auto:
            application->userConfig.resolution = RT64::UserConfiguration::Resolution::WindowIntegerScale;
            application->userConfig.downsampleMultiplier = 1;
            break;
        case ultramodern::renderer::Resolution::Original:
            application->userConfig.resolution = RT64::UserConfiguration::Resolution::Manual;
            application->userConfig.resolutionMultiplier = std::max(config.ds_option, 1);
            application->userConfig.downsampleMultiplier = std::max(config.ds_option, 1);
            break;
        case ultramodern::renderer::Resolution::Original2x:
            application->userConfig.resolution = RT64::UserConfiguration::Resolution::Manual;
            application->userConfig.resolutionMultiplier = 2.0 * std::max(config.ds_option, 1);
            application->userConfig.downsampleMultiplier = std::max(config.ds_option, 1);
            break;
    }

    switch (config.hr_option) {
        default:
        case ultramodern::renderer::HUDRatioMode::Original:
            application->userConfig.extAspectRatio = RT64::UserConfiguration::AspectRatio::Original;
            break;
        case ultramodern::renderer::HUDRatioMode::Clamp16x9:
            application->userConfig.extAspectRatio = RT64::UserConfiguration::AspectRatio::Manual;
            application->userConfig.extAspectTarget = 16.0/9.0;
            break;
        case ultramodern::renderer::HUDRatioMode::Full:
            application->userConfig.extAspectRatio = RT64::UserConfiguration::AspectRatio::Expand;
            break;
    }

    application->userConfig.aspectRatio = to_rt64(config.ar_option);
    application->userConfig.antialiasing = to_rt64(config.msaa_option);
    application->userConfig.refreshRate = to_rt64(config.rr_option);
    application->userConfig.refreshRateTarget = config.rr_manual_value;
    application->userConfig.internalColorFormat = to_rt64(config.hpfb_option);
    application->userConfig.displayBuffering = RT64::UserConfiguration::DisplayBuffering::Triple;
}

ultramodern::renderer::SetupResult map_setup_result(RT64::Application::SetupResult rt64_result) {
    switch (rt64_result) {
        case RT64::Application::SetupResult::Success:
            return ultramodern::renderer::SetupResult::Success;
        case RT64::Application::SetupResult::DynamicLibrariesNotFound:
            return ultramodern::renderer::SetupResult::DynamicLibrariesNotFound;
        case RT64::Application::SetupResult::InvalidGraphicsAPI:
            return ultramodern::renderer::SetupResult::InvalidGraphicsAPI;
        case RT64::Application::SetupResult::GraphicsAPINotFound:
            return ultramodern::renderer::SetupResult::GraphicsAPINotFound;
        case RT64::Application::SetupResult::GraphicsDeviceNotFound:
            return ultramodern::renderer::SetupResult::GraphicsDeviceNotFound;
    }

    fprintf(stderr, "Unhandled `RT64::Application::SetupResult` ?\n");
    assert(false);
    std::exit(EXIT_FAILURE);
}

ultramodern::renderer::GraphicsApi map_graphics_api(RT64::UserConfiguration::GraphicsAPI api) {
    switch (api) {
        case RT64::UserConfiguration::GraphicsAPI::D3D12:
            return ultramodern::renderer::GraphicsApi::D3D12;
        case RT64::UserConfiguration::GraphicsAPI::Vulkan:
            return ultramodern::renderer::GraphicsApi::Vulkan;
        case RT64::UserConfiguration::GraphicsAPI::Metal:
            return ultramodern::renderer::GraphicsApi::Metal;
        case RT64::UserConfiguration::GraphicsAPI::Automatic:
            return ultramodern::renderer::GraphicsApi::Auto;
        default:
            break;
    }

    fprintf(stderr, "Unhandled `RT64::UserConfiguration::GraphicsAPI` ?\n");
    assert(false);
    std::exit(EXIT_FAILURE);
}

renderer::RT64Context::RT64Context(uint8_t* rdram, ultramodern::renderer::WindowHandle window_handle, ultramodern::renderer::PresentationMode presentation_mode, bool debug) {
    static unsigned char dummy_rom_header[0x40];
    recompui::set_render_hooks();

    // Set up the RT64 application core fields.
    RT64::Application::Core appCore{};
#if defined(_WIN32)
    appCore.window = window_handle.window;
#elif defined(__linux__) || defined(__ANDROID__)
    appCore.window = window_handle;
#elif defined(__EMSCRIPTEN__)
    // RT64 draws on the page's canvas, the one SDL's window is.
    appCore.window = "#canvas";
#elif defined(__APPLE__)
    appCore.window.window = window_handle.window;
    appCore.window.view = window_handle.view;
#endif

    appCore.checkInterrupts = dummy_check_interrupts;
#if defined(__EMSCRIPTEN__)
    appCore.rdpDone = rdp_done;
#endif

    appCore.HEADER = dummy_rom_header;
    appCore.RDRAM = rdram;
    appCore.DMEM = DMEM;
    appCore.IMEM = IMEM;

    appCore.MI_INTR_REG = &MI_INTR_REG;

    appCore.DPC_START_REG = &DPC_START_REG;
    appCore.DPC_END_REG = &DPC_END_REG;
    appCore.DPC_CURRENT_REG = &DPC_CURRENT_REG;
    appCore.DPC_STATUS_REG = &DPC_STATUS_REG;
    appCore.DPC_CLOCK_REG = &DPC_CLOCK_REG;
    appCore.DPC_BUFBUSY_REG = &DPC_BUFBUSY_REG;
    appCore.DPC_PIPEBUSY_REG = &DPC_PIPEBUSY_REG;
    appCore.DPC_TMEM_REG = &DPC_TMEM_REG;

    ultramodern::renderer::ViRegs *vi_regs = ultramodern::renderer::get_vi_regs();
    appCore.VI_STATUS_REG = &vi_regs->VI_STATUS_REG;
    appCore.VI_ORIGIN_REG = &vi_regs->VI_ORIGIN_REG;
    appCore.VI_WIDTH_REG = &vi_regs->VI_WIDTH_REG;
    appCore.VI_INTR_REG = &vi_regs->VI_INTR_REG;
    appCore.VI_V_CURRENT_LINE_REG = &vi_regs->VI_V_CURRENT_LINE_REG;
    appCore.VI_TIMING_REG = &vi_regs->VI_TIMING_REG;
    appCore.VI_V_SYNC_REG = &vi_regs->VI_V_SYNC_REG;
    appCore.VI_H_SYNC_REG = &vi_regs->VI_H_SYNC_REG;
    appCore.VI_LEAP_REG = &vi_regs->VI_LEAP_REG;
    appCore.VI_H_START_REG = &vi_regs->VI_H_START_REG;
    appCore.VI_V_START_REG = &vi_regs->VI_V_START_REG;
    appCore.VI_V_BURST_REG = &vi_regs->VI_V_BURST_REG;
    appCore.VI_X_SCALE_REG = &vi_regs->VI_X_SCALE_REG;
    appCore.VI_Y_SCALE_REG = &vi_regs->VI_Y_SCALE_REG;

    // Set up the RT64 application configuration fields.
    RT64::ApplicationConfiguration appConfig;
    appConfig.useConfigurationFile = false;

    // RT64 keeps its log and its inspector's layout in a per-user folder of its own, or in the launcher's when one
    // started the game (file::get_launcher_data_path).
    if (std::filesystem::path launcher_data = recompui::file::get_launcher_data_path(); !launcher_data.empty()) {
        appConfig.dataPath = launcher_data;
        appConfig.detectDataPath = false;
    }

    // Create the RT64 application.
    app = std::make_unique<RT64::Application>(appCore, appConfig);
    app->emulatorConfig.framebuffer.renderToRAM = render_to_ram;
    app->emulatorConfig.framebuffer.renderToRAMLate = render_to_ram_late;
    app->emulatorConfig.framebuffer.renderToRAMLateDepthOnly = render_to_ram_late_depth_only;

    // Set initial user config settings based on the current settings.
    auto& cur_config = ultramodern::renderer::get_graphics_config();
    set_application_user_config(app.get(), cur_config);
    app->userConfig.developerMode = debug;
    // Force gbi depth branches to prevent LODs from kicking in.
    app->enhancementConfig.f3dex.forceBranch = true;
    // Pick mip-map levels by the output resolution (Texture LOD's Sharp), or as the console does (its Original).
    app->enhancementConfig.textureLOD.scale = texture_lod_scale;
    // Sample every texture at its nearest texel (Texture Filtering's Nearest), or with the filter each draw set.
    app->enhancementConfig.textureFilter.forcePoint = texture_filter_point;
    // Set the target presentation mode.
    app->enhancementConfig.presentation.mode = to_rt64(presentation_mode);
    // Present a newly drawn game frame in place of the last frames interpolated from the one before (a game's option).
    app->enhancementConfig.presentation.newestFrameFirst = newest_frame_first;
    // The console's grain on noise-dithered draws (a game's option).
    app->enhancementConfig.ditherNoise.consoleStrength = console_grain;
    // Pick an API if the user has set an override.
    switch (cur_config.api_option) {
        case ultramodern::renderer::GraphicsApi::D3D12:
            app->userConfig.graphicsAPI = RT64::UserConfiguration::GraphicsAPI::D3D12;
            break;
        case ultramodern::renderer::GraphicsApi::Vulkan:
            app->userConfig.graphicsAPI = RT64::UserConfiguration::GraphicsAPI::Vulkan;
            break;
        case ultramodern::renderer::GraphicsApi::Metal:
            app->userConfig.graphicsAPI = RT64::UserConfiguration::GraphicsAPI::Metal;
            break;
        case ultramodern::renderer::GraphicsApi::Auto:
        default:
            app->userConfig.graphicsAPI = RT64::UserConfiguration::GraphicsAPI::Automatic;
            break;
    }

    // Set up the RT64 application.
    uint32_t thread_id = 0;
#ifdef _WIN32
    thread_id = window_handle.thread_id;
#endif
    setup_result = map_setup_result(app->setup(thread_id));
    // Get the API that RT64 chose.
    chosen_api = map_graphics_api(app->chosenGraphicsAPI);
    if (setup_result != ultramodern::renderer::SetupResult::Success) {
        app = nullptr;
        return;
    }

    // RT64 marks where it reads each display list's commands from, so a load from ROM can wait for a list it would land
    // on (ultramodern's displaylists.cpp; nullptr, so none, without ULTRAMODERN_LOADS_WAIT_FOR_DISPLAY_LISTS).
    app->state->displayListReads = ultramodern::displaylist_reads();

    // Set the application's fullscreen state.
    app->setFullScreen(cur_config.wm_option == ultramodern::renderer::WindowMode::Fullscreen);

    // Check if the selected device actually supports MSAA sample positions and MSAA for for the formats that will be used
    // and downgrade the configuration accordingly.
    if (app->device->getCapabilities().sampleLocations) {
        plume::RenderSampleCounts color_sample_counts = app->device->getSampleCountsSupported(plume::RenderFormat::R8G8B8A8_UNORM);
        plume::RenderSampleCounts depth_sample_counts = app->device->getSampleCountsSupported(plume::RenderFormat::D32_FLOAT);
        plume::RenderSampleCounts common_sample_counts = color_sample_counts & depth_sample_counts;
        device_max_msaa = compute_max_supported_aa(common_sample_counts);
        sample_positions_supported = true;
    }
    else {
        device_max_msaa = RT64::UserConfiguration::Antialiasing::None;
        sample_positions_supported = false;
    }

    recompui::config::graphics::update_msaa_supported(sample_positions_supported);

    high_precision_fb_enabled = app->shaderLibrary->usesHDR;
}

renderer::RT64Context::~RT64Context() = default;

// What RDRAM held as a copy of the game's state was last put back, a save state or a step of a rewind (rdram_put_back()),
// and what of it each framebuffer drawn since was found to hold: its bytes and their hash. Empty until the first.
struct FramebufferRecord {
    uint32_t bytes;
    uint64_t hash;
};
constexpr size_t rdram_size = 8 * 1024 * 1024;
static std::vector<uint8_t> replaced_rdram;
static std::unordered_map<uint32_t, FramebufferRecord> framebuffer_records;

// Where in RDRAM the screen has been shown from.
static std::unordered_set<uint32_t> shown_origins;

// Screen updates since RDRAM was last put back, counted up to frames_alone_updates, and how many more have the game's
// frames shown alone, with none drawn between them.
constexpr uint32_t frames_alone_updates = 8;
static uint32_t updates_since_put_back = frames_alone_updates;
static uint32_t frames_alone_left = 0;
// A rate above any display's, which RT64 draws no frames between for.
constexpr uint32_t frames_alone_speed = 1000;

// Whether the screen is yet to show a frame drawn since RDRAM was last put back, RT64's count of writes to framebuffers
// as it was, and how many screen updates have been left out waiting for one.
static bool frame_awaited = false;
static uint64_t writes_at_put_back = 0;
static uint32_t updates_left_out = 0;

// After each display list.
static void keep_framebuffer_records(RT64::State &state) {
    if (replaced_rdram.empty()) {
        return;
    }

    for (auto &[address, framebuffer] : state.framebufferManager.framebuffers) {
        const size_t end = size_t(framebuffer.addressStart) + framebuffer.RAMBytes;
        if ((framebuffer.RAMBytes == 0) || (end > replaced_rdram.size())) {
            continue;
        }

        // One made since has no hash, and one drawn further down than before has the hash of fewer bytes.
        const auto it = framebuffer_records.find(address);
        const bool grown = (it != framebuffer_records.end()) && (framebuffer.RAMHash == it->second.hash) && (framebuffer.RAMBytes != it->second.bytes);
        if ((framebuffer.RAMHash == 0) || grown) {
            framebuffer.RAMHash = XXH3_64bits(replaced_rdram.data() + framebuffer.addressStart, framebuffer.RAMBytes);
            framebuffer_records[address] = { framebuffer.RAMBytes, framebuffer.RAMHash };
        }
    }
}

// Whether to leave a screen update out, for what the game shows was drawn before it was put back: a frame of another
// moment, or none. The screen keeps what it has until the game shows one drawn since, but for a game that draws none.
static bool leave_update_out(RT64::Application &app, const RT64::VI &vi) {
    if (!frame_awaited) {
        return false;
    }

    RT64::State &state = *app.state;
    const RT64::Framebuffer *shown = state.framebufferManager.find(state.framebufferManager.shownAddress(vi));
    if ((shown != nullptr) && (shown->lastWriteTimestamp > writes_at_put_back)) {
        // Held, a rewind has the game draw one frame after each step back, and where its copies are an even number of
        // frames apart, each is drawn into the same one of its two framebuffers. RT64 presents the screen again where its
        // registers differ from the last update's, so it presented hardly any of them: the screen stood still until the
        // rewind was let go.
        app.presentNextScreen();
        frame_awaited = false;
        updates_left_out = 0;
        return false;
    }

    if (updates_left_out >= frames_alone_updates) {
        return false;
    }
    updates_left_out++;
    return true;
}

void renderer::RT64Context::send_dl(const OSTask* task) {
    check_texture_pack_actions();
    if (app->enhancementConfig.presentation.newestFrameFirst != newest_frame_first) {
        app->enhancementConfig.presentation.newestFrameFirst = newest_frame_first;
        app->updateEnhancementConfig();
    }
    // Read where the display list's frame gets its rate, on this thread.
    app->enhancementConfig.presentation.gameSpeed = (frames_alone_left > 0) ? frames_alone_speed : game_speed.load();
    if (app->enhancementConfig.ditherNoise.consoleStrength != console_grain) {
        app->enhancementConfig.ditherNoise.consoleStrength = console_grain;
        app->updateEnhancementConfig();
    }
    if ((app->enhancementConfig.textureLOD.scale != texture_lod_scale) ||
        (app->enhancementConfig.textureFilter.forcePoint != texture_filter_point)) {
        app->enhancementConfig.textureLOD.scale = texture_lod_scale;
        app->enhancementConfig.textureFilter.forcePoint = texture_filter_point;
        app->updateEnhancementConfig();
    }
    app->state->rsp->reset();
    app->interpreter->loadUCodeGBI(task->t.ucode & 0x3FFFFFF, task->t.ucode_data & 0x3FFFFFF, true);
#if defined(__EMSCRIPTEN__)
    sending_game_dl = true;
#endif
    app->processDisplayLists(app->core.RDRAM, task->t.data_ptr & 0x3FFFFFF, 0, true);
#if defined(__EMSCRIPTEN__)
    sending_game_dl = false;
#endif
    keep_framebuffer_records(*app->state);
    ultramodern::displaylist_read();
}

void renderer::RT64Context::send_dummy_workload(uint32_t fb_address) {
    app->state->listProcessBegin();
    app->state->rdp->setColorImage(G_IM_FMT_RGBA, G_IM_SIZ_16b, 320, fb_address);
    // G_AD_DISABLE | G_CD_MAGICSQ | G_CK_NONE | G_TC_FILT | G_TF_BILERP | G_TT_NONE | G_TL_TILE | G_TD_CLAMP | G_TP_PERSP | G_CYC_FILL | G_PM_NPRIMITIVE
    // G_AC_NONE | G_ZS_PIXEL | G_RM_NOOP | G_RM_NOOP2
    app->state->rdp->setOtherMode(0x382C30, 0);
    app->state->rdp->fillRect(0, 0, 320 << 2, 240 << 2);
#ifdef __EMSCRIPTEN__
    // Not copied to RDRAM: the dummy framebuffer is game memory once the game starts, and on a page these lists can
    // fall seconds behind the VIs that queue them (each copy waits for the GPU), so the copies would land on what the
    // game has loaded there (Donkey Kong 64 keeps its code and audio microcode at 0x80700000).
    app->state->setRenderToRAM(0);
#endif
    app->state->fullSync();
    app->state->listProcessEnd();
}

void renderer::RT64Context::update_screen() {
    check_refresh_rate_changes();
    // A black screen shows nothing: its origin may be anything.
    if (*app->core.VI_H_START_REG != 0) {
        shown_origins.insert(*app->core.VI_ORIGIN_REG & 0x1FFFFFFF);
    }
    updates_since_put_back = std::min(updates_since_put_back + 1, frames_alone_updates);
    frames_alone_left -= (frames_alone_left > 0) ? 1 : 0;
    if (!leave_update_out(*app, app->core.decodeVI())) {
        app->updateScreen();
    }
}

void renderer::RT64Context::rdram_put_back(const uint32_t (&shown)[2]) {
    // What RDRAM held of the framebuffers is put back too, and RT64 takes a change there for the CPU's writes and shows
    // it over the first frame drawn after. So a framebuffer the screen is shown from keeps its picture until the game
    // draws it again, and any other whose RDRAM changed is dropped, as the memory may be something else where the game
    // went back to. What RDRAM holds now is no write, nor for one made anew (keep_framebuffer_records()). All the game
    // has shown are kept, not only the two shown now and next: held, a rewind goes back again after each frame, and a
    // game with three showed one dropped a step earlier, black.
    RT64::State &state = *app->state;
    const uint8_t *rdram = app->core.RDRAM;
    replaced_rdram.assign(rdram, rdram + rdram_size);
    framebuffer_records.clear();
    std::vector<uint32_t> dropped;
    shown_origins.insert(std::begin(shown), std::end(shown));
    for (auto &[address, framebuffer] : state.framebufferManager.framebuffers) {
        if (framebuffer.RAMBytes == 0) {
            continue;
        }

        const uint8_t *now = rdram + framebuffer.addressStart;
        const uint64_t hash = XXH3_64bits(now, framebuffer.RAMBytes);
        const uint32_t start = framebuffer.addressStart, end = start + framebuffer.RAMBytes;
        const bool is_shown = std::any_of(shown_origins.begin(), shown_origins.end(), [&](uint32_t at) { return at >= start && at < end; });
        const std::vector<uint8_t> &drawn = framebuffer.drawnRAM;
        const bool changed = drawn.empty() ? (hash != framebuffer.RAMHash) : !std::equal(drawn.begin(), drawn.end(), now);
        if (changed && !is_shown) {
            dropped.push_back(address);
            continue;
        }

        framebuffer.RAMHash = hash;
        framebuffer_records[address] = { framebuffer.RAMBytes, hash };
        framebuffer.RAMHashCopied = false;
        if (!drawn.empty()) {
            framebuffer.drawnRAM.assign(now, now + drawn.size());
            framebuffer.cpuChangedBytes = 0;
        }
    }

    app->memoryPutBack(dropped);

    // The frame drawn last isn't the one before the next: matched against it, the first frame between was drawn through a
    // camera halfway from one scene's to the other's, once, after a load. So the first frames after are shown alone. Not
    // again while a rewind is held, whose steps are a frame apart.
    if (updates_since_put_back >= frames_alone_updates) {
        frames_alone_left = frames_alone_updates;
    }
    updates_since_put_back = 0;
    frame_awaited = true;
    writes_at_put_back = state.framebufferManager.writeTimestamp;
}

#ifdef __EMSCRIPTEN__
void renderer::RT64Context::prepare_for_game() {
    app->prepareForGame();
}
#endif

void renderer::RT64Context::shutdown() {
    if (app != nullptr) {
        app->end();
    }
}

bool renderer::RT64Context::update_config(const ultramodern::renderer::GraphicsConfig& old_config, const ultramodern::renderer::GraphicsConfig& new_config) {
    if (old_config == new_config) {
        return false;
    }

    if (new_config.wm_option != old_config.wm_option) {
        app->setFullScreen(new_config.wm_option == ultramodern::renderer::WindowMode::Fullscreen);
    }

    set_application_user_config(app.get(), new_config);

    // When updating the user configuration, only discard framebuffers if an option was changed that affects the resolution.
    bool resolution_changed = new_config.res_option != old_config.res_option;
    bool aspect_ratio_changed = new_config.ar_option != old_config.ar_option;
    bool downsampling_changed = new_config.ds_option != old_config.ds_option;
    bool msaa_changed = new_config.msaa_option != old_config.msaa_option;
    app->updateUserConfig(resolution_changed || aspect_ratio_changed || downsampling_changed || msaa_changed);

    if (msaa_changed) {
        app->updateMultisampling();
    }
    return true;
}

void renderer::RT64Context::enable_instant_present() {
    // Enable the present early presentation mode for minimal latency.
    app->enhancementConfig.presentation.mode = RT64::EnhancementConfiguration::Presentation::Mode::PresentEarly;

    app->updateEnhancementConfig();
}

uint32_t renderer::RT64Context::get_display_framerate() const {
    return app->presentQueue->ext.sharedResources->swapChainRate;
}

float renderer::RT64Context::get_resolution_scale() const {
    constexpr int ReferenceHeight = 240;
    switch (app->userConfig.resolution) {
        case RT64::UserConfiguration::Resolution::WindowIntegerScale:
            if (app->sharedQueueResources->swapChainHeight > 0) {
                return std::max(float((app->sharedQueueResources->swapChainHeight + ReferenceHeight - 1) / ReferenceHeight), 1.0f);
            }
            else {
                return 1.0f;
            }
        case RT64::UserConfiguration::Resolution::Manual:
            return float(app->userConfig.resolutionMultiplier);
        case RT64::UserConfiguration::Resolution::Original:
        default:
            return 1.0f;
    }
}

void renderer::RT64Context::check_texture_pack_actions() {
    bool packs_changed = false;
    TexturePackAction cur_action;
    while (texture_pack_action_queue.try_dequeue(cur_action)) {
        std::visit(overloaded{
            [&](TexturePackDisableAction &to_disable) {
                enabled_texture_packs.erase(to_disable.mod_id);
                packs_changed = true;
            },
            [&](TexturePackEnableAction &to_enable) {
                enabled_texture_packs.insert(to_enable.mod_id);
                packs_changed = true;
            },
            [&](TexturePackSecondaryDisableAction &to_override_disable) {
                secondary_disabled_texture_packs.insert(to_override_disable.mod_id);
                packs_changed = true;
            },
            [&](TexturePackSecondaryEnableAction &to_override_enable) {
                secondary_disabled_texture_packs.erase(to_override_enable.mod_id);
                packs_changed = true;
            },
            [&](TexturePackUpdateAction &) {
                packs_changed = true;
            }
        }, cur_action);
    }

    // If any packs were disabled, unload all packs and load all the active ones.
    if (packs_changed) {
        // Sort the enabled texture packs in reverse order so that earlier ones override later ones.
        std::vector<std::string> sorted_texture_packs{};
        sorted_texture_packs.reserve(enabled_texture_packs.size());
        for (const std::string& mod : enabled_texture_packs) {
            if (!secondary_disabled_texture_packs.contains(mod)) {
                sorted_texture_packs.emplace_back(mod);
            }
        }

        std::sort(sorted_texture_packs.begin(), sorted_texture_packs.end(),
            [](const std::string& lhs, const std::string& rhs) {
                return recomp::mods::get_mod_order_index(lhs) > recomp::mods::get_mod_order_index(rhs);
            }
        );

        // Build the path list from the sorted mod list.
        std::vector<RT64::ReplacementDirectory> replacement_directories;
        replacement_directories.reserve(enabled_texture_packs.size());
        for (const std::string &mod_id : sorted_texture_packs) {
            replacement_directories.emplace_back(RT64::ReplacementDirectory(recomp::mods::get_mod_filename(mod_id)));
        }

        if (!replacement_directories.empty()) {
            app->textureCache->loadReplacementDirectories(replacement_directories);
        }
        else {
            app->textureCache->clearReplacementDirectories();
        }
    }
}

void renderer::RT64Context::check_refresh_rate_changes() {
    uint32_t new_refresh_rate = get_display_framerate();
    if (new_refresh_rate != last_refresh_rate) {
        if (new_refresh_rate > 0) {
            recompui::config::graphics::update_refresh_rate(new_refresh_rate);
        }

        last_refresh_rate = new_refresh_rate;
    }
}

RT64::UserConfiguration::Antialiasing renderer::RT64MaxMSAA() {
    return device_max_msaa;
}

std::unique_ptr<ultramodern::renderer::RendererContext> renderer::create_render_context(uint8_t* rdram, ultramodern::renderer::WindowHandle window_handle, ultramodern::renderer::PresentationMode presentation_mode, bool developer_mode) {
    return std::make_unique<renderer::RT64Context>(rdram, window_handle, presentation_mode, developer_mode);
}

void renderer::set_render_to_ram(bool enabled) {
    render_to_ram = enabled;
}

void renderer::set_render_to_ram_late(bool late) {
    render_to_ram_late = late;
}

void renderer::set_render_to_ram_late_depth_only(bool depth_only) {
    render_to_ram_late_depth_only = depth_only;
}

void renderer::set_newest_frame_first(bool newest_first) {
    newest_frame_first = newest_first;
}

void renderer::set_game_speed(uint32_t speed) {
    game_speed = speed;
}

void renderer::set_console_grain(float strength) {
    console_grain = strength;
}

void renderer::set_texture_lod(TextureLOD lod) {
    texture_lod_scale = lod == TextureLOD::Sharp;
}

// Not in renderer.h: only the Graphics tab's Texture Filtering sets it (ui_config_tab_graphics.cpp declares it).
namespace recompui::renderer {
    void set_texture_filter(TextureFilter filter) {
        texture_filter_point = filter == TextureFilter::Nearest;
    }
}

bool renderer::RT64SamplePositionsSupported() {
    return sample_positions_supported;
}

bool renderer::RT64HighPrecisionFBEnabled() {
    return high_precision_fb_enabled;
}

void renderer::trigger_texture_pack_update() {
    texture_pack_action_queue.enqueue(TexturePackUpdateAction{});
}

void renderer::enable_texture_pack(const recomp::mods::ModContext& context, const recomp::mods::ModHandle& mod) {
    texture_pack_action_queue.enqueue(TexturePackEnableAction{mod.manifest.mod_id});

    // Check for the texture pack enabled config option.
    const recomp::config::ConfigSchema& config_schema = context.get_mod_config_schema(mod.manifest.mod_id);
    auto find_it = config_schema.options_by_id.find(renderer::special_option_texture_pack_enabled);
    if (find_it != config_schema.options_by_id.end()) {
        const recomp::config::ConfigOption& config_option = config_schema.options[find_it->second];

        if (is_texture_pack_enable_config_option(config_option, false)) {
            uint32_t value = 0;

            recomp::config::ConfigValueVariant value_variant = context.get_mod_config_value(mod.manifest.mod_id, config_option.id);
            switch (config_option.type) {
                case recomp::config::ConfigOptionType::Enum: {
                    if (uint32_t* value_ptr = std::get_if<uint32_t>(&value_variant)) {
                        value = *value_ptr;
                    }
                    break;
                }
                case recomp::config::ConfigOptionType::Bool:
                    if (bool* value_ptr = std::get_if<bool>(&value_variant)) {
                        value = *value_ptr ? 1 : 0;
                    }
                    break;
                default:
                    break;
            }

            if (value) {
                renderer::secondary_enable_texture_pack(mod.manifest.mod_id);
            }
            else {
                renderer::secondary_disable_texture_pack(mod.manifest.mod_id);
            }
        }
    }
}

void renderer::disable_texture_pack(const recomp::mods::ModHandle& mod) {
    texture_pack_action_queue.enqueue(TexturePackDisableAction{mod.manifest.mod_id});
}

void renderer::secondary_enable_texture_pack(const std::string& mod_id) {
    texture_pack_action_queue.enqueue(TexturePackSecondaryEnableAction{mod_id});
}

void renderer::secondary_disable_texture_pack(const std::string& mod_id) {
    texture_pack_action_queue.enqueue(TexturePackSecondaryDisableAction{mod_id});
}


// HD texture enable option. Must be an enum with two options.
// The first option is treated as disabled and the second option is treated as enabled.
bool renderer::is_texture_pack_enable_config_option(const recomp::config::ConfigOption& option, bool show_errors) {
    if (option.id == renderer::special_option_texture_pack_enabled) {
        switch (option.type) {
            case recomp::config::ConfigOptionType::Enum: {
                const recomp::config::ConfigOptionEnum &option_enum = std::get<recomp::config::ConfigOptionEnum>(option.variant);
                if (option_enum.options.size() != 2) {
                    if (show_errors) {
                        recompui::message_box(("Mod has the special config option id for enabling an HD texture pack (\"" + renderer::special_option_texture_pack_enabled + "\"), but the config option doesn't have exactly 2 values.").c_str());
                    }
                    return false;
                }
                return true;
            }
            case recomp::config::ConfigOptionType::Bool:
                return true;
            default:
                if (show_errors) {
                    recompui::message_box(("Mod has the special config option id for enabling an HD texture pack (\"" + renderer::special_option_texture_pack_enabled + "\"), but the config option is not an enum.").c_str());
                }
                return false;
        }
    }
    return false;
}
