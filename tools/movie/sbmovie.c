/* sbmovie: the pinned SameBoy core without a window, for scripts that write
   SameBoy Qt input movies (see sbmovie.py and docs/movies.md).

   A frame here is exactly one iteration of Emulator::run in src/emulator.cpp:
   set the joypad masks of all four players, then run the core until its next
   vblank callback. A movie starts from a save state; Qt and this library both
   load that state first, so the first frame begins from the same core state in
   both. Keep this loop in step with Emulator::run, or replays drift. */
#include <Core/gb.h>
#include "core_version.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define SBM_EXPORT __declspec(dllexport)
#else
#define SBM_EXPORT __attribute__((visibility("default")))
#endif

static GB_gameboy_t *gb;
static uint32_t *pixels;
static bool frame_ready;
static uint64_t frame_count;

static void vblank(GB_gameboy_t *g, GB_vblank_type_t type) { (void)g; (void)type; frame_ready = true; }
static uint32_t encode(GB_gameboy_t *g, uint8_t r, uint8_t gg, uint8_t b)
{ (void)g; return 0xff000000u | (uint32_t)r << 16 | (uint32_t)gg << 8 | b; }

static void quiet(GB_gameboy_t *g, const char *text, GB_log_attributes_t attributes)
{ (void)g; (void)text; (void)attributes; }

static void set_pixels(void)
{
    free(pixels);
    pixels = calloc((size_t)GB_get_screen_width(gb) * GB_get_screen_height(gb), sizeof(uint32_t));
    GB_set_pixels_output(gb, pixels);
}

SBM_EXPORT void sbm_close(void)
{
    if (gb) { GB_free(gb); GB_dealloc(gb); gb = NULL; }
    free(pixels); pixels = NULL;
}

/* Powers on `model` (a GB_model_t) with the boot ROM and ROM images and runs the
   boot ROM until it hands over to the cartridge. seed fixes the power-on RAM.
   Returns 0 on success. */
SBM_EXPORT int sbm_open(const uint8_t *boot, size_t boot_size, const uint8_t *rom, size_t rom_size,
                        int model, uint64_t seed)
{
    sbm_close();
    GB_random_seed(seed);
    gb = GB_alloc();
    if (!gb) return 1;
    GB_init(gb, (GB_model_t)model);
    GB_set_log_callback(gb, quiet);
    GB_set_rgb_encode_callback(gb, encode);
    GB_set_vblank_callback(gb, vblank);
    GB_set_turbo_mode(gb, true, true); /* as Emulator::run: the frontend paces, no frame is skipped */
    GB_set_border_mode(gb, GB_BORDER_SGB);
    GB_set_rendering_disabled(gb, false);
    set_pixels();
    if (boot_size) GB_load_boot_rom_from_buffer(gb, boot, boot_size);
    GB_load_rom_from_buffer(gb, rom, rom_size);
    for (unsigned long i = 0; !gb->boot_rom_finished; i++) {
        if (i > 100000000ul) return 2;
        GB_run(gb);
    }
    frame_count = 0;
    return 0;
}

SBM_EXPORT size_t sbm_state_size(void) { return gb ? GB_get_save_state_size(gb) : 0; }
SBM_EXPORT void sbm_save_state(uint8_t *buffer) { GB_save_state_to_buffer(gb, buffer); }
/* A state does not carry the joypad's last keys, so after any load start from all keys
   released with nothing bouncing, exactly as SameBoy Qt does (settleMovieJoypad). */
static void settle_joypad(void)
{
    GB_set_emulate_joypad_bouncing(gb, false);
    for (unsigned player = 0; player < 4; player++) {
        GB_set_use_faux_analog_inputs(gb, player, false);
        GB_set_key_mask_for_player(gb, (GB_key_mask_t)0, player);
    }
    GB_set_emulate_joypad_bouncing(gb, true);
}

SBM_EXPORT int sbm_load_state(const uint8_t *buffer, size_t size)
{
    int error = GB_load_state_from_buffer(gb, buffer, size);
    if (!error) { set_pixels(); settle_joypad(); }
    return error;
}

/* One frame with `keys` (GB_key_mask_t: right 1, left 2, up 4, down 8, a 16,
   b 32, select 64, start 128) held by player 1. */
SBM_EXPORT void sbm_frame(uint8_t keys)
{
    for (unsigned player = 0; player < 4; player++) {
        GB_set_use_faux_analog_inputs(gb, player, false);
        GB_set_key_mask_for_player(gb, (GB_key_mask_t)(player ? 0 : keys), player);
    }
    frame_ready = false;
    while (!frame_ready) GB_run(gb);
    frame_count++;
}

/* The SameBoy Qt version and the SameBoy core commit this library was built from. */
SBM_EXPORT const char *sbm_app_version(void) { return SAMEBOY_QT_VERSION; }
SBM_EXPORT const char *sbm_core_commit(void) { return SAMEBOY_CORE_COMMIT; }
SBM_EXPORT uint64_t sbm_frame_count(void) { return frame_count; }
SBM_EXPORT uint8_t sbm_peek(uint16_t address) { return GB_safe_read_memory(gb, address); }
SBM_EXPORT uint16_t sbm_pc(void) { return GB_get_registers(gb)->pc; }
SBM_EXPORT unsigned sbm_width(void) { return GB_get_screen_width(gb); }
SBM_EXPORT unsigned sbm_height(void) { return GB_get_screen_height(gb); }
SBM_EXPORT const uint32_t *sbm_pixels(void) { return pixels; }
