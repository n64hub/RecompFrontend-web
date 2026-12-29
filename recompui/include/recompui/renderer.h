#pragma once

#include <unordered_set>
#include <filesystem>

#include "common/rt64_user_configuration.h"
#include "ultramodern/renderer_context.hpp"
#include "librecomp/config.hpp"
#include "librecomp/mods.hpp"

namespace RT64 {
    struct Application;
}

namespace recompui {
    namespace renderer {
        inline const std::string special_option_texture_pack_enabled = "_recomp_texture_pack_enabled";

        class RT64Context final : public ultramodern::renderer::RendererContext {
        public:
            ~RT64Context() override;
            RT64Context(uint8_t *rdram, ultramodern::renderer::WindowHandle window_handle, ultramodern::renderer::PresentationMode presentation_mode, bool developer_mode);

            bool valid() override { return static_cast<bool>(app); }

            bool update_config(const ultramodern::renderer::GraphicsConfig &old_config, const ultramodern::renderer::GraphicsConfig &new_config) override;

            void enable_instant_present() override;
            void send_dl(const OSTask *task) override;
            void send_dummy_workload(uint32_t fb_address) override;
            void update_screen() override;
            void rdram_put_back(const uint32_t (&shown)[2]) override;
#ifdef __EMSCRIPTEN__
            // RT64 builds what the game's boot draws with before the game starts (RT64::Application::prepareForGame()).
            void prepare_for_game() override;
#endif
            void shutdown() override;
            uint32_t get_display_framerate() const override;
            float get_resolution_scale() const override;

        private:
            std::unique_ptr<RT64::Application> app;
            std::unordered_set<std::string> enabled_texture_packs;
            std::unordered_set<std::string> secondary_disabled_texture_packs;
            uint32_t last_refresh_rate = 0;

            void check_texture_pack_actions();
            void check_refresh_rate_changes();
        };

        std::unique_ptr<ultramodern::renderer::RendererContext> create_render_context(uint8_t *rdram, ultramodern::renderer::WindowHandle window_handle, ultramodern::renderer::PresentationMode presentation_mode, bool developer_mode);

        // Whether RT64 copies each frame it draws back into RDRAM (its render to RAM, on unless turned off), which a game
        // that reads its own frames on the CPU needs. A render context reads it when it is made. It costs a second draw
        // of the frame at the N64's resolution, and in a browser a wait of 5-6 ms per display list for the copy.
        void set_render_to_ram(bool enabled);

        // Whether that copy reaches RDRAM a display list late (RT64's renderToRAMLate, off unless turned on), so a list
        // doesn't wait for it. A game whose CPU reads a frame it has just drawn reads the one before then.
        void set_render_to_ram_late(bool late);

        // Whether that late copy brings only the framebuffers drawn as depth buffers (RT64's renderToRAMLateDepthOnly, off
        // unless turned on), for a game whose CPU reads its depth but never its frames. In a browser each framebuffer
        // copied is a readback of its own, and the colour ones cost a page with a large canvas the most.
        void set_render_to_ram_late_depth_only(bool depth_only);

        // Whether a game frame drawn while the last frames interpolated from the one before still wait to be shown takes
        // their place (RT64's presentation.newestFrameFirst, off until turned on), so it is presented at the display's
        // next refresh, not one later. For a game's lower input lag option; desktop builds only (a page keeps its
        // presents). A render context takes a change before its next display list.
        void set_newest_frame_first(bool newest_first);

        // How many times as fast as its console the game runs from here on (1 until set): a game's fast-forward, whose
        // frames RT64 then interpolates and presents at the rate they come (its presentation.gameSpeed), not at the
        // console's. A render context takes a change before its next display list.
#define RECOMPUI_GAME_SPEED 1
        void set_game_speed(uint32_t speed);

        // How strong the console's grain is on draws that ask for noise dithering (RT64's ditherNoise.consoleStrength):
        // 0, the default, draws the noise as upstream RT64 does; above it, every such draw, 3D too, gets grain a
        // console pixel big, that many times RT64's noise range (2 is about the console's). For a game's option. A
        // render context takes a change before its next display list.
        void set_console_grain(float strength);

        // Which mip-map level a texture is drawn with (the Graphics tab's Texture LOD). Sharp picks the level by the
        // resolution drawn at (RT64's textureLOD.scale), so at 1080p each level comes in about 4.5 times as far out as on
        // a console; Original picks it as the console does at 240p, so the far ground blurs into a game's distance fog as
        // it was made to. A render context takes a change before its next display list.
        enum class TextureLOD {
            Sharp,
            Original,
        };
        void set_texture_lod(TextureLOD lod);

        // How textures are filtered (the Graphics tab's Texture Filtering, RT64's textureFilter.forcePoint). Original
        // filters each draw as the game set it, which in many games mixes point-sampled and bilinear art; Nearest samples
        // every texture at its nearest texel. Only the tab sets it (ui_config_tab_graphics.cpp), so its setter isn't
        // declared here: a game's own copy of the option would be a second row beside the tab's.
        enum class TextureFilter {
            Original,
            Nearest,
        };

        RT64::UserConfiguration::Antialiasing RT64MaxMSAA();
        bool RT64SamplePositionsSupported();
        bool RT64HighPrecisionFBEnabled();

        void trigger_texture_pack_update();
        void enable_texture_pack(const recomp::mods::ModContext& context, const recomp::mods::ModHandle& mod);
        void disable_texture_pack(const recomp::mods::ModHandle& mod);
        void secondary_enable_texture_pack(const std::string& mod_id);
        void secondary_disable_texture_pack(const std::string& mod_id);

        // Texture pack enable option. Must be an enum with two options.
        // The first option is treated as disabled and the second option is treated as enabled.
        bool is_texture_pack_enable_config_option(const recomp::config::ConfigOption& option, bool show_errors);
    }
}
