/*
 * Web host: the game in a page, as WebAssembly (wasm32-wasip1, built as a
 * "reactor": no main, the page calls the exports below).  The page reads
 * the map's files from a folder the player picks (nothing is uploaded),
 * copies them into this module's memory (web_alloc, web_add_file) and
 * starts the game; then, every animation frame, it passes the keys
 * (web_key) and the time (web_advance) and, when there is a new frame, draws
 * the picture (web_picture).
 * The original timing, as in the SDL host: physics at 120 Hz, the picture
 * at 60 Hz.  Sound: the game's AdLib writes are queued (web_audio_*); the
 * page hands them to the AudioWorklet, which runs the Nuked-OPL3 emulator in
 * its own small module (opl_worklet.c).
 * The minimap: the map's picture (web_minimap) and where the cars are
 * (web_car_*).  Or the OpenGL renderer (gl_renderer.cpp and rz/) draws
 * the frame itself with WebGL 2 on the page's canvas (web/webgl.js), and the
 * page draws its text (web_text_*).  See web/terep2.js.
 */
#include <cstdlib>
#include <cstring>
#include <string>
#include <strings.h>
#include <vector>
#include "../common/pcx.hpp"
#include "../host/host.hpp"
#include "web.hpp"

#define EXPORT(name) extern "C" __attribute__((export_name(name)))

namespace {

struct File {
    std::string name;
    uint8_t *data;              // from web_alloc, owned here
    size_t size;
};
std::vector<File> files;        // the map's, by their names (any case)

bool running = false;
bool paused = false;            // no physics ticks (the page's checkpoint editor)
uint32_t ticks = 0;             // physics ticks since the start of the game
bool opengl = false;            // this game is drawn by the OpenGL renderer
int canvas_w = 1, canvas_h = 1; // the OpenGL renderer's canvas, in pixels (web_canvas_size)
double tick_ms = 0, frame_ms = 0;  // time not yet spent on ticks / frames (a little below 0: early)
double since_frame_ms = 0;      // since the last frame drawn: how far the OpenGL renderer's camera goes

// The page's animation frames come about every 1/60 s, but not exactly: a
// tick or a frame is done that much early (and the next one that much later)
// rather than wait for the next animation frame, or the same picture would
// show twice and then the game would jump, and the ticks of a frame would go
// 1, 3 instead of 2, 2.
constexpr double TICK_MS = 1000.0 / 120, FRAME_MS = 1000.0 / 60;
constexpr double TICK_EARLY_MS = 1, FRAME_EARLY_MS = 2;
std::vector<uint32_t> picture;  // the last frame, RGBA

// The AdLib writes not yet taken by the page: reg << 8 | value, or
// AUDIO_RESET (the chip as just switched on, before a new game).
constexpr uint32_t AUDIO_RESET = 0x80000000;
std::vector<uint32_t> audio;

void chip_write(uint8_t reg, uint8_t value)
{
    audio.push_back((uint32_t)reg << 8 | value);
}

struct Text {
    float x, y, size;           // canvas pixels: where the top left corner is, the font's size
    uint32_t rgb;               // 0xRRGGBB
    std::string text;           // lines split by '\n'
};
std::vector<Text> texts;        // the OpenGL renderer's texts of the last frame

const File *find_file(const char *name)
{
    for (const File &f : files)
        if (strcasecmp(f.name.c_str(), name) == 0)
            return &f;
    return nullptr;
}

void stop_game()
{
    if (running) {
        if (opengl)
            gl_stop();
        host_free_game();
    }
    running = false;
}

} // namespace

// The map's files, read from memory with the case of the name ignored, as
// the SDL host does on the disk.
FILE *data_fopen(const char *name)
{
    const File *f = find_file(name);
    return f ? fmemopen(f->data, f->size, "rb") : nullptr;
}

const uint8_t *web_file(const char *name, int32_t *size)
{
    const File *f = find_file(name);
    *size = f ? (int32_t)f->size : 0;
    return f ? f->data : nullptr;
}

bool web_paused()
{
    return paused;
}

void web_text(float x, float y, float size, const uint8_t *rgb, const char *text)
{
    texts.push_back({ x, y, size, (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2], text });
}

bool host_init_state()
{
    state_reset();
    return true;
}

void host_free_game()
{
    game_free();
}

EXPORT("web_alloc") void *web_alloc(size_t n)
{
    return malloc(n ? n : 1);
}

EXPORT("web_free") void web_free(void *p)
{
    free(p);
}

// A file of the map: data from web_alloc, which is kept (freed by web_clear_files).
EXPORT("web_add_file") void web_add_file(const char *name, uint8_t *data, size_t size)
{
    files.push_back({ name, data, size });
}

EXPORT("web_clear_files") void web_clear_files()
{
    for (File &f : files)
        free(f.data);
    files.clear();
}

// Sound (on) or not, for the games started from now on.
EXPORT("web_audio_start") void web_audio_start(bool on)
{
    opl_write_hook = on ? chip_write : nullptr;
    audio.clear();
}

// The AdLib writes queued since the last web_audio_clear: web_audio_count()
// uint32 at web_audio_writes() (see chip_write).  The page takes them after
// each web_start and web_advance.
EXPORT("web_audio_writes") const uint32_t *web_audio_writes() { return audio.data(); }
EXPORT("web_audio_count") int web_audio_count() { return (int)audio.size(); }
EXPORT("web_audio_clear") void web_audio_clear() { audio.clear(); }

// A game on the files added, at a render scale (1..MAX_RENDER_SCALE) and with
// the extra options (fix_ice_bug, hide_banner), drawn by the game itself or,
// with gl, by the OpenGL renderer (web_canvas_size first), in a quality (0
// high, 1 medium, 2 low).  Returns false if the map cannot be played (no
// car1.dat...) or the renderer cannot start.
EXPORT("web_start") bool web_start(int scale, bool fix_ice, bool hide_banner, bool gl, int quality)
{
    stop_game();
    render_scale = scale < 1 ? 1 : scale > MAX_RENDER_SCALE ? MAX_RENDER_SCALE : scale;
    extra_options.fix_ice_bug = fix_ice;
    extra_options.hide_banner = hide_banner;
    host_init_state();
    audio.clear();                      // what the last game left: not to be heard
    if (opl_write_hook)
        audio.push_back(AUDIO_RESET);   // game_init sets the AdLib up again
    if (game_init() != 0 || world.num_cars <= 0)
        return false;
    opengl = gl;
    texts.clear();
    if (opengl && !gl_start(canvas_w, canvas_h, quality)) {
        host_free_game();
        return false;
    }
    tick_ms = frame_ms = 0;
    since_frame_ms = FRAME_MS;
    paused = false;
    ticks = 0;
    running = true;
    return true;
}

EXPORT("web_stop") void web_stop()
{
    stop_game();
}

// The OpenGL renderer's canvas, in pixels: before web_start, and whenever
// its size changes.
EXPORT("web_canvas_size") void web_canvas_size(int w, int h)
{
    canvas_w = w < 1 ? 1 : w;
    canvas_h = h < 1 ? 1 : h;
    if (running && opengl)
        gl_resize(canvas_w, canvas_h);
}

// One physics tick now, paused or not (the page's single step, physics
// frozen for screenshots); the picture follows at the next frame.
EXPORT("web_step") void web_step()
{
    if (!running)
        return;
    physics_tick();
    ticks++;
    if (opengl)
        gl_tick();
}

// The software renderer's scale during a game (the pause menu): 1..MAX_RENDER_SCALE.
EXPORT("web_set_scale") void web_set_scale(int scale)
{
    if (running && !opengl)
        game_set_scale(scale < 1 ? 1 : scale > MAX_RENDER_SCALE ? MAX_RENDER_SCALE : scale);
}

// The OpenGL renderer's draw distance (DRAW_DISTANCE_MIN..MAX tiles): any time.
EXPORT("web_draw_distance") void web_draw_distance(int tiles)
{
    gl_set_draw_distance(tiles < DRAW_DISTANCE_MIN ? DRAW_DISTANCE_MIN
                             : tiles > DRAW_DISTANCE_MAX ? DRAW_DISTANCE_MAX : tiles);
}

// The physics stopped (the cars stand still, the picture goes on) or not.
EXPORT("web_pause") void web_pause(bool on)
{
    paused = on;
}

// The physics ticks since the start of the game (120 a second; none while
// paused): the page's race clock.
EXPORT("web_ticks") uint32_t web_ticks() { return ticks; }

// The OpenGL renderer's free camera, for the page's checkpoint editor (see
// gl_free_camera): on, at (x, y, z) looking along (fx, fy, fz), in tiles,
// x a column, y a row, z up; off, back to the game's camera.
EXPORT("web_free_camera") void web_free_camera(bool on, float x, float y, float z, float fx, float fy, float fz)
{
    if (running && opengl) {
        const float eye[3] = { x, y, z }, forward[3] = { fx, fy, fz };
        gl_free_camera(on, eye, forward);
    }
}

// The checkpoint editor's view (see gl_editor_view), or the game's.
EXPORT("web_editor_view") void web_editor_view(bool on)
{
    if (running && opengl)
        gl_editor_view(on);
}

// Discs projected from above on the cars (the checkpoints, as they are on
// the ground): count RzDecal (8 floats each) at p, up to RZ_MAX_DECALS.
EXPORT("web_decals") void web_decals(const RzDecal *p, int count)
{
    if (running && opengl)
        gl_set_decals(p, count);
}

// The checkpoints' vapour at their foot: count circles (x, y, diameter,
// alpha: 4 floats each) at p, puffs every spacing tiles around them, of the
// colour rgb (0xRRGGBB); made and animated by the renderer (the cars' smoke
// sprites) until the next call (0 clears).  See gl_smoke_rings.
EXPORT("web_smoke_rings") void web_smoke_rings(const SmokeRing *p, int count, float spacing, unsigned rgb)
{
    if (running && opengl)
        gl_smoke_rings(p, count, spacing, rgb);
}

// The OpenGL renderer's camera of the last frame, for the page to draw over
// it (the checkpoints): RZ_VIEW_FLOATS floats, see rzGetView; null without it.
EXPORT("web_view") const float *web_view()
{
    return running && opengl ? gl_view() : nullptr;
}

// The map's heights: 256 x 256 bytes, row by row (a row is a y); a byte is
// 16/256 of a tile.
EXPORT("web_heightmap") const uint8_t *web_heightmap() { return heightmap(); }

// A key: a PC scancode (set 1), | 0x80 when released.
EXPORT("web_key") void web_key(int scancode)
{
    if (running)
        game_key((uint8_t)scancode);
}

// ms more of time: the physics ticks and the frames it holds.  Returns true
// when it made a new frame: the picture in web_picture, or with the OpenGL
// renderer already on the canvas, with its texts in web_text_*.
EXPORT("web_advance") bool web_advance(double ms)
{
    if (!running)
        return false;
    if (ms < 0)
        ms = 0;                         // the first animation frame can come stamped before the start
    if (ms > 250)
        ms = 250;                       // after a stall (a hidden tab): do not try to catch up
    profPhase("physics");               // the page's timing graph (web.hpp); the page ends it
    for (tick_ms += ms; tick_ms >= TICK_MS - TICK_EARLY_MS; tick_ms -= TICK_MS) {
        if (paused)
            continue;
        physics_tick();
        ticks++;
        if (opengl)
            gl_tick();
    }
    profPhase("game");
    frame_ms += ms;
    since_frame_ms += ms;
    if (frame_ms < FRAME_MS - FRAME_EARLY_MS)
        return false;
    frame_ms -= FRAME_MS;
    if (frame_ms > FRAME_MS)
        frame_ms = 0;                   // more than a frame behind: not to be made up
    const float frames = (float)(since_frame_ms / FRAME_MS);     // slower than 60 Hz: more than 1
    since_frame_ms = 0;
    if (opengl) {
        texts.clear();
        gl_frame(frames);
        return true;
    }
    game_frame();                       // its Esc never comes: the page keeps it
    const int n = screen_w() * screen_h();
    picture.resize((size_t)n);
    const uint8_t *scr = screen();
    for (int i = 0; i < n; i++) {
        const uint8_t *c = host_palette(scr[i]);
        picture[i] = 0xff000000u | (uint32_t)c[2] << 16 | (uint32_t)c[1] << 8 | c[0];
    }
    return true;
}

// The software renderer's last frame: web_width() x web_height() RGBA pixels.
EXPORT("web_picture") const uint32_t *web_picture() { return picture.data(); }

// The OpenGL renderer's texts of the last frame (see Text).
EXPORT("web_text_count") int web_text_count() { return (int)texts.size(); }
EXPORT("web_text_x") float web_text_x(int i) { return texts[i].x; }
EXPORT("web_text_y") float web_text_y(int i) { return texts[i].y; }
EXPORT("web_text_size") float web_text_size(int i) { return texts[i].size; }
EXPORT("web_text_rgb") uint32_t web_text_rgb(int i) { return texts[i].rgb; }
EXPORT("web_text_str") const char *web_text_str(int i) { return texts[i].text.c_str(); }

EXPORT("web_width") int web_width() { return screen_w(); }
EXPORT("web_height") int web_height() { return screen_h(); }

// The minimap's picture: 256 x 256 RGBA, each cell of the map in its colour,
// darker where it is low (as the SDL host's minimap).
EXPORT("web_minimap") const uint32_t *web_minimap()
{
    static uint32_t pixels[256 * 256];
    for (int i = 0; i < 256 * 256; i++) {
        const uint8_t *rgb = host_palette(colormap()[i]);
        int light = 150 + heightmap()[i] * 106 / 255;
        pixels[i] = 0xff000000u | (uint32_t)(rgb[2] * light >> 8) << 16 |
                    (uint32_t)(rgb[1] * light >> 8) << 8 | (uint32_t)(rgb[0] * light >> 8);
    }
    return pixels;
}

// A PCX image decoded for the page's previews, with the game's decoder:
// web_pcx takes the file (from web_alloc, not kept), then its size, its
// pixels (palette indices, row by row) and its palette (768 bytes of RGB,
// null if it has none).
static PcxImage preview;
EXPORT("web_pcx") bool web_pcx(const uint8_t *file, size_t size) { return preview.decode(file, size); }
EXPORT("web_pcx_width") int web_pcx_width() { return preview.width; }
EXPORT("web_pcx_height") int web_pcx_height() { return preview.height; }
EXPORT("web_pcx_pixels") const uint8_t *web_pcx_pixels() { return preview.pixels.data(); }
EXPORT("web_pcx_palette") const uint8_t *web_pcx_palette() { return preview.palette.empty() ? nullptr : preview.palette.data(); }

// The cars for the minimap: where each one's reference point is, in map
// cells (0..256, x to the right, y down), and where it points, in 32 steps
// (0 up the map, clockwise), as the SDL host's minimap.
EXPORT("web_car_count") int web_car_count() { return running ? world.num_cars : 0; }
EXPORT("web_car_followed") int web_car_followed() { return world.player_car[0]; }
EXPORT("web_car_x") double web_car_x(int i) { return car_get(i).ref_vertex().pos.x.raw / 16777216.0; }
EXPORT("web_car_y") double web_car_y(int i) { return car_get(i).ref_vertex().pos.y.raw / 16777216.0; }
// Its wheels (the vertices that are one), where each one is, as the
// reference point: the page's race (a checkpoint is passed when a wheel goes
// in).
static const CarVertex *car_wheel(int i, int k)
{
    for (const CarVertex &v : car_get(i).points)
        if (v.is_wheel() && k-- == 0)
            return &v;
    return nullptr;
}
EXPORT("web_car_wheel_count") int web_car_wheel_count(int i)
{
    int n = 0;
    for (const CarVertex &v : car_get(i).points)
        n += v.is_wheel();
    return n;
}
EXPORT("web_car_wheel_x") double web_car_wheel_x(int i, int k) { return car_wheel(i, k)->pos.x.raw / 16777216.0; }
EXPORT("web_car_wheel_y") double web_car_wheel_y(int i, int k) { return car_wheel(i, k)->pos.y.raw / 16777216.0; }
// heights: in tiles (as the OpenGL renderer's, kept off the underflow of a
// car upside down in a low part of the map, gl_renderer.cpp's tiles())
static double height_tiles(const Pos &p) { return (p.z.raw < 0xfe000000 ? p.z.raw : 0) / 16777216.0; }
EXPORT("web_car_wheel_z") double web_car_wheel_z(int i, int k) { return height_tiles(car_wheel(i, k)->pos); }
EXPORT("web_car_z") double web_car_z(int i) { return height_tiles(car_get(i).ref_vertex().pos); }
EXPORT("web_car_heading") int web_car_heading(int i)
{
    const CarVertex *v = car_get(i).vertices();
    Vec3 d = (v[6].pos - v[4].pos) + (v[7].pos - v[5].pos);
    Angle a = fx_atan2((int16_t)(d.x >> 16), (int16_t)-(d.y >> 16));
    return ((a.bits() + 0x8000 / 32) / (0x10000 / 32)) % 32;
}
