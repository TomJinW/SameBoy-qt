/* sbmovie: the pinned SameBoy core without a window, for scripts that write
   SameBoy Qt input movies and for script-driven debugging (see sbmovie.py and
   docs/movies.md). Each core is a handle, so two can run linked.

   A frame here is exactly one iteration of Emulator::run in src/emulator.cpp:
   set the joypad masks of all four players, then run the core until its next
   vblank callback. A movie starts from a save state; Qt and this library both
   load that state first (and settle the joypad), so the first frame begins from
   the same core state in both. Keep this loop in step with Emulator::run, or
   replays drift.

   Debugging (watches, breakpoints, trace, calls, writes, the printer, a link)
   never changes what the core emulates by itself, but writes, register changes,
   calls and links do change the game; the library marks such a core "altered"
   so that sbmovie.py refuses to write a movie its inputs alone cannot replay. */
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

enum { WATCH_EXEC = 1, WATCH_READ = 2, WATCH_WRITE = 4 };
#define MAX_WATCHES 256
#define MAX_HITS 65536

typedef struct {
    uint8_t kinds; bool stop, used;
    int bank;                 /* -1: any bank */
    uint16_t low, high;
    uint64_t count;
} sbm_watch;

/* One watch hit: the access and the CPU at that moment, plus six stack words. */
typedef struct {
    uint64_t frame;
    uint16_t watch, kind, bank, address, value, pc, pc_bank;
    uint16_t af, bc, de, hl, sp;
    uint16_t stack[6];
} sbm_hit;

typedef struct sbm_core sbm_core;
struct sbm_core {
    GB_gameboy_t *gb;
    uint32_t *pixels;
    bool frame_ready, frame_open, altered, stop_requested;
    uint8_t frame_keys;
    uint64_t frame_count;
    /* watches */
    sbm_watch watches[MAX_WATCHES];
    unsigned watch_count; uint8_t watch_kinds;
    sbm_hit *hits; unsigned hit_count; uint64_t hits_dropped;
    /* trace of executed bank:pc */
    uint32_t *trace; size_t trace_size, trace_pos;
    /* call() */
    bool call_active; GB_registers_t call_saved;
    /* printer */
    uint32_t *paper; unsigned paper_rows;
    /* link */
    sbm_core *partner; bool link_bit; long link_offset; bool link_primary;
};

static uint32_t encode(GB_gameboy_t *g, uint8_t r, uint8_t gg, uint8_t b)
{ (void)g; return 0xff000000u | (uint32_t)r << 16 | (uint32_t)gg << 8 | b; }
static void quiet(GB_gameboy_t *g, const char *text, GB_log_attributes_t attributes)
{ (void)g; (void)text; (void)attributes; }
static sbm_core *core_of(GB_gameboy_t *g) { return GB_get_user_data(g); }
static void vblank(GB_gameboy_t *g, GB_vblank_type_t type) { (void)type; core_of(g)->frame_ready = true; }

static void set_pixels(sbm_core *c)
{
    free(c->pixels);
    c->pixels = calloc((size_t)GB_get_screen_width(c->gb) * GB_get_screen_height(c->gb), sizeof(uint32_t));
    GB_set_pixels_output(c->gb, c->pixels);
}

/* The bank an address belongs to right now: ROMX, cartridge RAM, WRAMX or VRAM. */
static uint16_t bank_of(GB_gameboy_t *g, uint16_t address)
{
    GB_direct_access_t access;
    if (address < 0x4000) access = GB_DIRECT_ACCESS_ROM0;
    else if (address < 0x8000) access = GB_DIRECT_ACCESS_ROM;
    else if (address < 0xa000) access = GB_DIRECT_ACCESS_VRAM;
    else if (address < 0xc000) access = GB_DIRECT_ACCESS_CART_RAM;
    else if (address >= 0xd000 && address < 0xe000) access = GB_DIRECT_ACCESS_RAM;
    else return 0;
    size_t size; uint16_t bank = 0;
    GB_get_direct_access(g, access, &size, &bank);
    return bank;
}

static void record(sbm_core *c, unsigned index, unsigned kind, uint16_t address, uint8_t value)
{
    sbm_watch *w = &c->watches[index];
    w->count++;
    if (w->stop) c->stop_requested = true;
    if (c->hit_count >= MAX_HITS) { c->hits_dropped++; return; }
    if (!c->hits) c->hits = malloc(sizeof(sbm_hit) * MAX_HITS);
    if (!c->hits) { c->hits_dropped++; return; }
    const GB_registers_t *r = GB_get_registers(c->gb);
    sbm_hit *h = &c->hits[c->hit_count++];
    h->frame = c->frame_count; h->watch = index; h->kind = kind;
    h->bank = bank_of(c->gb, address); h->address = address; h->value = value;
    /* An execute hit reports the instruction itself (the CPU has already fetched its opcode). */
    h->pc = kind == WATCH_EXEC ? address : r->pc; h->pc_bank = bank_of(c->gb, h->pc);
    h->af = r->af; h->bc = r->bc; h->de = r->de; h->hl = r->hl; h->sp = r->sp;
    for (unsigned k = 0; k < 6; k++) {
        uint16_t sp = r->sp + 2 * k;
        h->stack[k] = GB_safe_read_memory(c->gb, sp) | GB_safe_read_memory(c->gb, sp + 1) << 8;
    }
}

static void check(sbm_core *c, unsigned kind, uint16_t address, uint8_t value)
{
    for (unsigned i = 0; i < c->watch_count; i++) {
        const sbm_watch *w = &c->watches[i];
        if (!w->used || !(w->kinds & kind) || address < w->low || address > w->high) continue;
        if (w->bank >= 0 && address >= 0x4000 && bank_of(c->gb, address) != w->bank) continue;
        record(c, i, kind, address, value);
    }
}

static void executed(GB_gameboy_t *g, uint16_t address, uint8_t opcode)
{
    (void)opcode;
    sbm_core *c = core_of(g);
    if (c->call_active && address == c->call_saved.pc && GB_get_registers(g)->sp == c->call_saved.sp) {
        *GB_get_registers(g) = c->call_saved;   /* the called routine returned */
        c->call_active = false;
    }
    if (c->trace) c->trace[c->trace_pos++ % c->trace_size] = (uint32_t)bank_of(g, address) << 16 | address;
    if (c->watch_kinds & WATCH_EXEC) check(c, WATCH_EXEC, address, opcode);
}
static uint8_t read_hook(GB_gameboy_t *g, uint16_t address, uint8_t data)
{
    sbm_core *c = core_of(g);
    if (c->watch_kinds & WATCH_READ) check(c, WATCH_READ, address, data);
    return data;
}
static bool write_hook(GB_gameboy_t *g, uint16_t address, uint8_t data)
{
    sbm_core *c = core_of(g);
    if (c->watch_kinds & WATCH_WRITE) check(c, WATCH_WRITE, address, data);
    return true;
}
static void update_hooks(sbm_core *c)
{
    c->watch_kinds = 0;
    for (unsigned i = 0; i < c->watch_count; i++) if (c->watches[i].used) c->watch_kinds |= c->watches[i].kinds;
    /* Read and write hooks cost time on every access; install them only while needed. */
    GB_set_read_memory_callback(c->gb, c->watch_kinds & WATCH_READ ? read_hook : NULL);
    GB_set_write_memory_callback(c->gb, c->watch_kinds & WATCH_WRITE ? write_hook : NULL);
    GB_set_execution_callback(c->gb, c->trace || c->call_active || (c->watch_kinds & WATCH_EXEC) ? executed : NULL);
}

/* A state does not carry the joypad's last keys, so after any load start from all keys
   released with nothing bouncing, exactly as SameBoy Qt does (settleMovieJoypad). */
static void settle_joypad(sbm_core *c)
{
    GB_set_emulate_joypad_bouncing(c->gb, false);
    for (unsigned player = 0; player < 4; player++) {
        GB_set_use_faux_analog_inputs(c->gb, player, false);
        GB_set_key_mask_for_player(c->gb, (GB_key_mask_t)0, player);
    }
    GB_set_emulate_joypad_bouncing(c->gb, true);
}

SBM_EXPORT void sbm_close(sbm_core *c)
{
    if (!c) return;
    if (c->partner) { c->partner->partner = NULL; GB_disconnect_serial(c->partner->gb); }
    if (c->gb) { GB_free(c->gb); GB_dealloc(c->gb); }
    free(c->pixels); free(c->hits); free(c->trace); free(c->paper); free(c);
}

/* Powers on `model` (a GB_model_t) with the boot ROM and ROM images, loads the battery
   (may be empty) and runs the boot ROM until it hands over to the cartridge. seed fixes
   the power-on RAM. Returns NULL on failure. */
SBM_EXPORT sbm_core *sbm_open(const uint8_t *boot, size_t boot_size, const uint8_t *rom, size_t rom_size,
                             int model, uint64_t seed, const uint8_t *battery, size_t battery_size)
{
    sbm_core *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    GB_random_seed(seed);
    c->gb = GB_alloc();
    if (!c->gb) { free(c); return NULL; }
    GB_init(c->gb, (GB_model_t)model);
    GB_set_user_data(c->gb, c);
    GB_set_log_callback(c->gb, quiet);
    GB_set_rgb_encode_callback(c->gb, encode);
    GB_set_vblank_callback(c->gb, vblank);
    GB_set_turbo_mode(c->gb, true, true); /* as Emulator::run: the frontend paces, no frame is skipped */
    GB_set_border_mode(c->gb, GB_BORDER_SGB);
    /* A clock synced to the host would differ on every run: count emulated time, as SameBoy Qt
       does while it records or plays a movie. */
    GB_set_rtc_mode(c->gb, GB_RTC_MODE_ACCURATE);
    set_pixels(c);
    if (boot_size) GB_load_boot_rom_from_buffer(c->gb, boot, boot_size);
    GB_load_rom_from_buffer(c->gb, rom, rom_size);
    if (battery_size) GB_load_battery_from_buffer(c->gb, battery, battery_size);
    for (unsigned long i = 0; !c->gb->boot_rom_finished; i++) {
        if (i > 100000000ul) { sbm_close(c); return NULL; }
        GB_run(c->gb);
    }
    return c;
}

SBM_EXPORT size_t sbm_state_size(sbm_core *c) { return GB_get_save_state_size(c->gb); }
SBM_EXPORT void sbm_save_state(sbm_core *c, uint8_t *buffer) { GB_save_state_to_buffer(c->gb, buffer); }
SBM_EXPORT int sbm_load_state(sbm_core *c, const uint8_t *buffer, size_t size)
{
    int error = GB_load_state_from_buffer(c->gb, buffer, size);
    if (!error) {
        set_pixels(c); settle_joypad(c);
        c->frame_open = false; c->call_active = false; update_hooks(c);
    }
    return error;
}
/* The GB_model_t of a state, or -1. */
SBM_EXPORT int sbm_state_model(const uint8_t *buffer, size_t size)
{
    GB_model_t model;
    return GB_get_state_model_from_buffer(buffer, size, &model) ? -1 : (int)model;
}

SBM_EXPORT int sbm_battery_size(sbm_core *c) { return GB_save_battery_size(c->gb); }
SBM_EXPORT int sbm_save_battery(sbm_core *c, uint8_t *buffer, size_t size) { return GB_save_battery_to_buffer(c->gb, buffer, size); }

/* Runs one frame with `keys` (GB_key_mask_t: right 1, left 2, up 4, down 8, a 16, b 32,
   select 64, start 128) held by player 1; a linked partner runs alongside in lockstep.
   Returns 1 when the frame completed, 0 when a stop watch fired first: the next call
   then finishes that frame (with other keys it is no longer a plain movie frame). */
SBM_EXPORT int sbm_frame(sbm_core *c, uint8_t keys)
{
    if (!c->frame_open) {
        for (unsigned player = 0; player < 4; player++) {
            GB_set_use_faux_analog_inputs(c->gb, player, false);
            GB_set_key_mask_for_player(c->gb, (GB_key_mask_t)(player ? 0 : keys), player);
        }
        c->frame_keys = keys; c->frame_open = true; c->frame_ready = false;
    }
    else if (keys != c->frame_keys) {
        c->altered = true;
        GB_set_key_mask_for_player(c->gb, (GB_key_mask_t)keys, 0);
        c->frame_keys = keys;
    }
    c->stop_requested = false;
    if (c->partner) c->partner->stop_requested = false;
    while (!c->frame_ready) {
        sbm_core *p = c->partner;
        if (p) {
            /* Lockstep, as sbl: whichever core is behind runs next. */
            if (c->link_offset <= 0) c->link_offset += GB_run(c->gb);
            else c->link_offset -= GB_run(p->gb);
        }
        else GB_run(c->gb);
        if (c->stop_requested || (p && p->stop_requested)) return 0;
    }
    c->frame_open = false;
    c->frame_count++;
    if (c->partner) c->partner->frame_count++;
    return 1;
}

SBM_EXPORT uint64_t sbm_frame_count(sbm_core *c) { return c->frame_count; }
SBM_EXPORT int sbm_altered(sbm_core *c) { return c->altered; }

/* ---- memory and registers ---- */
SBM_EXPORT uint8_t sbm_peek(sbm_core *c, uint16_t address) { return GB_safe_read_memory(c->gb, address); }
SBM_EXPORT void sbm_peekn(sbm_core *c, uint16_t address, uint8_t *out, unsigned count)
{ for (unsigned i = 0; i < count; i++) out[i] = GB_safe_read_memory(c->gb, (uint16_t)(address + i)); }
/* Writes through the CPU bus (MBC registers included); marks the core altered. */
SBM_EXPORT void sbm_poke(sbm_core *c, uint16_t address, const uint8_t *data, unsigned count)
{
    c->altered = true;
    for (unsigned i = 0; i < count; i++) GB_write_memory(c->gb, (uint16_t)(address + i), data[i]);
}
/* af bc de hl sp pc, then the current ROMX, WRAMX and cartridge RAM banks. */
SBM_EXPORT void sbm_registers(sbm_core *c, uint16_t *out)
{
    const GB_registers_t *r = GB_get_registers(c->gb);
    out[0] = r->af; out[1] = r->bc; out[2] = r->de; out[3] = r->hl; out[4] = r->sp; out[5] = r->pc;
    out[6] = bank_of(c->gb, 0x4000); out[7] = bank_of(c->gb, 0xd000); out[8] = bank_of(c->gb, 0xa000);
}
SBM_EXPORT void sbm_set_registers(sbm_core *c, const uint16_t *in)
{
    GB_registers_t *r = GB_get_registers(c->gb);
    c->altered = true;
    r->af = in[0]; r->bc = in[1]; r->de = in[2]; r->hl = in[3]; r->sp = in[4]; r->pc = in[5];
}
/* Pushes PC and jumps to `address`; when the routine returns to that PC with that SP, every
   register is restored (sbh's callr/callnb). Set the registers it needs first. */
SBM_EXPORT void sbm_call(sbm_core *c, uint16_t address)
{
    GB_registers_t *r = GB_get_registers(c->gb);
    c->altered = true;
    c->call_saved = *r;
    r->sp -= 2;
    GB_write_memory(c->gb, r->sp, c->call_saved.pc & 0xff);
    GB_write_memory(c->gb, (uint16_t)(r->sp + 1), c->call_saved.pc >> 8);
    r->pc = address;
    c->call_active = true;
    update_hooks(c);
}
SBM_EXPORT int sbm_call_active(sbm_core *c) { return c->call_active; }

/* ---- watches ---- */
/* kinds: 1 execute, 2 read, 4 write (combine); bank -1 for any; stop ends sbm_frame early.
   Returns the watch number, or -1 when all are in use. */
SBM_EXPORT int sbm_watch_add(sbm_core *c, unsigned kinds, uint16_t low, uint16_t high, int bank, int stop)
{
    unsigned i = 0;
    while (i < c->watch_count && c->watches[i].used) i++;
    if (i >= MAX_WATCHES) return -1;
    if (i == c->watch_count) c->watch_count++;
    c->watches[i] = (sbm_watch){(uint8_t)kinds, stop != 0, true, bank, low, high, 0};
    update_hooks(c);
    return (int)i;
}
SBM_EXPORT void sbm_watch_remove(sbm_core *c, int index)
{
    if (index >= 0 && (unsigned)index < c->watch_count) c->watches[index].used = false;
    update_hooks(c);
}
SBM_EXPORT uint64_t sbm_watch_count(sbm_core *c, int index)
{ return index >= 0 && (unsigned)index < c->watch_count ? c->watches[index].count : 0; }
SBM_EXPORT unsigned sbm_hit_count(sbm_core *c) { return c->hit_count; }
SBM_EXPORT uint64_t sbm_hits_dropped(sbm_core *c) { return c->hits_dropped; }
/* Copies up to max hits and empties the queue. */
SBM_EXPORT unsigned sbm_take_hits(sbm_core *c, sbm_hit *out, unsigned max)
{
    unsigned n = c->hit_count < max ? c->hit_count : max;
    if (n) memcpy(out, c->hits, n * sizeof(sbm_hit));
    c->hit_count = 0; c->hits_dropped = 0;
    return n;
}
SBM_EXPORT size_t sbm_hit_size(void) { return sizeof(sbm_hit); }

/* ---- trace ---- */
/* Keeps the last `size` executed instructions as bank << 16 | address; 0 turns it off. */
SBM_EXPORT int sbm_trace_enable(sbm_core *c, size_t size)
{
    free(c->trace); c->trace = NULL; c->trace_pos = 0; c->trace_size = 0;
    if (size) {
        c->trace = calloc(size, sizeof(uint32_t));
        if (!c->trace) { update_hooks(c); return -1; }
        c->trace_size = size;
    }
    update_hooks(c);
    return 0;
}
SBM_EXPORT uint64_t sbm_trace_position(sbm_core *c) { return c->trace_pos; }
/* The most recent instructions, oldest first; returns how many were copied. */
SBM_EXPORT size_t sbm_trace_read(sbm_core *c, uint32_t *out, size_t max)
{
    size_t have = c->trace_pos < c->trace_size ? c->trace_pos : c->trace_size;
    size_t n = have < max ? have : max;
    for (size_t i = 0; i < n; i++) out[i] = c->trace[(c->trace_pos - n + i) % c->trace_size];
    return n;
}

/* ---- printer ---- */
static void printed(GB_gameboy_t *g, uint32_t *image, uint8_t height, uint8_t top, uint8_t bottom, uint8_t exposure)
{
    (void)exposure;
    sbm_core *c = core_of(g);
    unsigned rows = (unsigned)top + height + bottom;
    uint32_t *paper = realloc(c->paper, (size_t)(c->paper_rows + rows) * 160 * sizeof(uint32_t));
    if (!paper) return;
    c->paper = paper;
    uint32_t *at = paper + (size_t)c->paper_rows * 160;
    for (unsigned i = 0; i < (unsigned)top * 160; i++) *at++ = 0xffffffff;
    memcpy(at, image, (size_t)height * 160 * sizeof(uint32_t)); at += (size_t)height * 160;
    for (unsigned i = 0; i < (unsigned)bottom * 160; i++) *at++ = 0xffffffff;
    c->paper_rows += rows;
}
SBM_EXPORT void sbm_printer_connect(sbm_core *c) { GB_connect_printer(c->gb, printed, NULL); }
SBM_EXPORT unsigned sbm_paper_rows(sbm_core *c) { return c->paper_rows; }
SBM_EXPORT const uint32_t *sbm_paper(sbm_core *c) { return c->paper; }
SBM_EXPORT void sbm_paper_clear(sbm_core *c) { free(c->paper); c->paper = NULL; c->paper_rows = 0; }

/* ---- link cable (as sbl) ---- */
static void bit_start(GB_gameboy_t *g, bool bit) { core_of(g)->link_bit = bit; }
static bool bit_end(GB_gameboy_t *g)
{
    sbm_core *c = core_of(g), *p = c->partner;
    if (!p) return true;
    bool received = GB_serial_get_data_bit(p->gb);
    GB_serial_set_data_bit(p->gb, c->link_bit);
    return received;
}
/* Links a (which drives the frames) with b; both are marked altered. */
SBM_EXPORT void sbm_link(sbm_core *a, sbm_core *b)
{
    a->partner = b; b->partner = a; a->link_offset = 0; a->link_primary = true; b->link_primary = false;
    a->altered = b->altered = true;
    GB_set_serial_transfer_bit_start_callback(a->gb, bit_start); GB_set_serial_transfer_bit_end_callback(a->gb, bit_end);
    GB_set_serial_transfer_bit_start_callback(b->gb, bit_start); GB_set_serial_transfer_bit_end_callback(b->gb, bit_end);
}
SBM_EXPORT void sbm_unlink(sbm_core *a)
{
    sbm_core *b = a->partner;
    if (!b) return;
    a->partner = b->partner = NULL;
    GB_disconnect_serial(a->gb); GB_disconnect_serial(b->gb);
}
/* Shifts the lockstep: the primary runs this many more cycles before the partner catches up. */
SBM_EXPORT void sbm_link_skew(sbm_core *a, long cycles) { a->link_offset -= cycles; }
/* Player 1's keys of a core that is driven as a partner (it has no frames of its own). */
SBM_EXPORT void sbm_set_keys(sbm_core *c, uint8_t keys)
{ GB_set_key_mask_for_player(c->gb, (GB_key_mask_t)keys, 0); }

/* ---- misc ---- */
/* The SameBoy Qt version and the SameBoy core commit this library was built from. */
SBM_EXPORT const char *sbm_app_version(void) { return SAMEBOY_QT_VERSION; }
SBM_EXPORT const char *sbm_core_commit(void) { return SAMEBOY_CORE_COMMIT; }
SBM_EXPORT unsigned sbm_width(sbm_core *c) { return GB_get_screen_width(c->gb); }
SBM_EXPORT unsigned sbm_height(sbm_core *c) { return GB_get_screen_height(c->gb); }
SBM_EXPORT const uint32_t *sbm_pixels(sbm_core *c) { return c->pixels; }
