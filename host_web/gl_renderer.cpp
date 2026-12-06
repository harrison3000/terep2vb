/*
 * The page's OpenGL renderer: the game's side of the renderizeitor library
 * (rz/, WebGL 2 on the page's canvas), which once was the SDL host's.  The
 * library draws the map and the cars its own way, with its own camera and
 * textures; the game's own drawing (game_frame) is not
 * called, so what game_frame does besides drawing is done here: the engine
 * sound, the keys that change the game (Tab, Q, [, ], F9) and the text, which
 * the page draws over the canvas (web_text).
 *
 * This file has a surprising amount of human generated code and gambiarras :)
 *
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include "../host/host.hpp"
#include "vec3f.hpp"
#include "rz/renderizeitor.h"
#include "web.hpp"

static RzContext* ctx;

// The internal camera's filter (IIR, one step per physics tick,
// gl_tick): the reference vertex and the camera's axes of the car it
// is on.  Only while it is on (the library smooths the other cameras);
// restarted when the car or the camera changes.
struct CamFilter {
    bool ready;                 // false: start from the next sample
    Vec3f pos;                  // the reference vertex (camera_pt), in tiles
    Vec3f vel;                  // its velocity, per tick, filtered
    Vec3f fwd, up;              // where the internal camera looks, and its up

    void step(Car &car, uint16_t camera_pt, bool up_bias);  // one tick; up_bias: F2
};

struct carrodef_s{
    int32_t id;
    int16_t n_points;
    uint16_t camera_pt;
    uint16_t wheel_pt[4];       // hub vertex of each wheel, in rzSetObjectWheels' order
};

carrodef_s carros[5];
int currTgt = 0;
// The camera of F1..F5: the low 4 bits the library's mode (RZ_CAMERA_*),
// CAM_UP for F2 (the internal one looking a little up, filtered more):
// F1 0x01, F2 0x11.
constexpr int CAM_UP = 0x10;
static int cam_mode = RZ_CAMERA_FOLLOW;
static bool free_cam = false;           // the page's free camera (gl_free_camera) instead of cam_mode
static bool cam_internal() { return (cam_mode & 0x0f) == RZ_CAMERA_INTERNAL; }
static CamFilter cam_filter;

static void updateCars();
static int isLine(uint16_t[], int);
static void loadCar(int);
static void updateSprites();
static void updatePuffs(float frames);
static void updateCamDists(float frames);

#define F_8_24(_val) ({ \
    const float scale = 1.0f / (float)(1 << 24); \
    float vv = _val;   \
    vv * scale;        \
})

#define F_UV(_u, _v, _uv) ({ \
    TexCoord uv_ = (_uv); \
    float scale = 1.0f / 65535.0f;      \
    _u = (float)uv_.u * scale; \
    _v = (float)uv_.v * scale; \
})

extern int broke_some_ice;

// How much of the way to the new sample the filters go each tick
// (120 Hz): light for F1, which follows the car, stronger for F2.
constexpr float CAM_FILTER_F1 = 0.35f;
constexpr float CAM_FILTER_F2 = 0.12f;
constexpr float CAM_FILTER_POS = 0.5f;
constexpr float CAM_FILTER_VEL = 0.20f;  // the reference vertex's velocity, for the position
constexpr float CAM_UP_BIAS_F2 = 0.7f;  // F2's up leans towards the sky

// Field of view (vertical, degrees): fixed in the internal cameras; in the
// chase camera FOV_SLOW up to FOV_SLOW_SPEED, then up to FOV_FAST at FOV_FAST_SPEED
// and over (tiles per tick; 0.1 is 12 tiles a second), squared in
// between; the other cameras keep the library's default.  Each frame
// fov_target is set for the camera and fov_current goes FOV_FILTER of the
// way to it (about half a second to settle): no jump in a crash, nor when
// changing camera.
constexpr float FOV_INTERNAL = 60, FOV_SLOW = 50, FOV_FAST = 70, FOV_DEFAULT = 50;
constexpr float FOV_SLOW_SPEED = 0.03f, FOV_FAST_SPEED = 0.1f, FOV_FILTER = 0.04f;
static float fov_target = FOV_SLOW, fov_current = FOV_SLOW;

// b -> a, from the 16.16 positions (any unit: only directions are used)
static Vec3f delta(const Pos &a, const Pos &b)
{
    Vec3 d = a - b;
    return { (float)d.x, (float)d.y, (float)d.z };
}

// A vertex of the game in the library's units (tiles), z kept off the
// underflow (a car upside down in a low part of the map).
static Vec3f tiles(const Pos &p)
{
    auto z = p.z.raw < 0xfe000000 ? p.z.raw : 0;
    return { F_8_24(p.x.raw), F_8_24(p.y.raw), F_8_24(z) };
}

// A velocity of the game (8.24 cells per tick) in tiles per tick.
static Vec3f tiles(const Vec3 &v) { return { F_8_24((float)v.x), F_8_24((float)v.y), F_8_24((float)v.z) }; }

static RzVertex rz(Vec3f v) { return { v.x, v.y, v.z }; }

static uint8_t banner_color;               // as game_frame's, which is not called here
static int draw_distance = DRAW_DISTANCE_DEFAULT;
static bool fog_changed = true;            // rzSetFog at the next frame

void gl_set_draw_distance(int tiles)
{
    draw_distance = tiles;
    fog_changed = true;
}

// The fog for a draw distance: it starts there and is complete at 1.5 times
// that, never past 120 tiles (the library's limit).  What is drawn (terrain,
// objects, shadows) ends where the fog does.
static void apply_fog()
{
    float start = (float)draw_distance;
    rzSetFog(ctx, start, std::min(start * 1.5f, 120.0f));
    fog_changed = false;
}

static int canvas_width, canvas_height;    // for the text

bool gl_start(int width, int height, int quality)
{
    free_cam = false;
    banner_color = 0;
    fog_changed = true;
    cam_mode = RZ_CAMERA_FOLLOW;            // the library's default
    fov_target = fov_current = FOV_SLOW;

    canvas_width = width;
    canvas_height = height;
    // the shadows, the GPU's heaviest work: high, three maps of 2048 (the
    // library's); medium, one of 2048 up to 25 tiles; low, one of 512 up to 20
    static const struct { int size, cascades; float reach; } shadows[] = { { 0, 3, 0 }, { 2048, 1, 25 }, { 512, 1, 20 } };
    const auto &q = shadows[quality < 0 ? 0 : quality > 2 ? 2 : quality];
    if (rzCreate(width, height, q.size, q.cascades, q.reach, &ctx) != RZ_OK) {
        const char *where = nullptr;
        const int32_t error = rzGetError(nullptr, &where);
        std::printf("OpenGL renderer: %s failed (error %d)\n", where ? where : "rzCreate", (int)error);
        return false;
    }
    // the map's layers: height and tile, 256 x 256, change while playing;
    // the tiles before the heights, so the terrain's mesh is built once
    rzSetTerrainScale(ctx, 1.0f, 16.0f/256.0f);
    int32_t size;
    const uint8_t *maptex = web_file(fname_maptex, &size);
    rzLoadTileAtlas(ctx, maptex, size);
    rzSetTileMap(ctx, colormap(), 256,256);
    rzSetHeightmap(ctx, heightmap(), 256,256);

    const uint8_t *textures = web_file(fname_textures, &size);
    if (textures)
        rzLoadFallbackTexture(ctx, textures, size);

    const char *where = nullptr;
    if (int32_t error = rzGetError(ctx, &where); error != RZ_OK){
        std::printf("OpenGL renderer: %s failed (error %d)\n", where ? where : "?", (int)error);
        rzDestroy(ctx);
        return false;
    }

    for(int i = 0; i < 5; i++){
        carros[i].id = -1;
        if(i >= world.num_cars){
            continue;
        }

        loadCar(i);

    }

    currTgt = 0;
    rzSetCameraTarget(ctx, carros[0].id, carros[0].camera_pt);

    updateCars();

    rzSetBackgroundColor(ctx, 255);

    // the cars' errors: said, but the game goes on (a car drawn wrong, or not at all)
    if (int32_t error = rzGetError(ctx, &where); error != RZ_OK)
        std::printf("OpenGL renderer: %s failed (error %d) loading the cars\n", where ? where : "?", (int)error);

    return true;
}

// game_frame's text, in the page's font: at (x, y) of the original 320 x 200
// screen, in palette colour colour.  That screen is fitted in the canvas and
// centred across, whatever the canvas's shape; the text of its top half stays
// at the canvas's top, that of the bottom half at its bottom (on a tall
// phone screen they do not end up in the middle).
static void draw_text(const char *s, int x, int y, uint8_t colour)
{
    std::string text;
    for (; *s && *s != 13; s++)
        if (*s == 27 && s[1])
            s++;                            // a colour change: ignored
        else
            text += *s == 9 ? ' ' : *s;
    const float px = std::min(canvas_width / 320.0f, canvas_height / 200.0f);   // canvas pixels per pixel of the original
    const float left = (canvas_width - 320 * px) / 2;
    const float top = y < 100 ? (y - 2) * px : canvas_height - (200 - (y - 2)) * px;
    web_text(left + x * px, top, 7.5f * px, host_palette(colour), text.c_str());
}

static void draw_texts()
{
    draw_text(title_text, 10, 10, 15);
    draw_text(subtitle_text, 100, 190, 15);
    if (!extra_options.hide_banner) {
        const char *banner = draw_distance <= DRAW_DISTANCE_MIN ? "Silent Terep2"
                           : draw_distance >= DRAW_DISTANCE_MAX ? "Terep2:\nDefinitive Edition"
                                                                : "GAMBIARRA FOREVER!";
        bool longer = draw_distance >= DRAW_DISTANCE_MAX;       // would run into the subtitle
        draw_text(banner, 5, longer ? 181 : 190, (uint8_t)(banner_color >> 2));
    }
    banner_color++;
}

// Another camera (F1..F5): the internal camera's filter starts again when
// the library's mode changes (not from F1 to F2 or back).
static void set_camera(int c)
{
    if (!free_cam)
        rzSetCamera(ctx, c & 0x0f);
    if ((c & 0x0f) != (cam_mode & 0x0f))
        cam_filter.ready = false;
    cam_mode = c;
}

// The keys game_frame would handle (keys[0] is the last key pressed); the
// cameras' keys are the library's business.
static void game_keys()
{
    switch (keys[0]) {
    case 0x0f:{                             // Tab: next car for view 1
        world.player_car[0]++;
        if (world.player_car[0] >= (uint16_t)world.num_cars){
            world.player_car[0] = 0;
        }
        world.player_car[1] = world.player_car[0];
        auto c = carros[world.player_car[0]];
        rzSetCameraTarget(ctx, c.id, c.camera_pt);
        currTgt = c.id;
        cam_filter.ready = false;
        break;
    }
    case 59: set_camera(RZ_CAMERA_INTERNAL); break;             // F1: internal
    case 60: set_camera(RZ_CAMERA_INTERNAL | CAM_UP); break;    // F2: internal, has a upright bias as the cars rolls
    case 61: set_camera(RZ_CAMERA_FOLLOW_FREEZE); break;        // F3: the chase camera stops where it is
    case 62: set_camera(RZ_CAMERA_FOLLOW); break;               // F4: chase
    case 63: set_camera(RZ_CAMERA_OVERVIEW); break;             // F5: overview
    case 0x1a:                              // [ and ]: gravity
        world.gravity += 50;
        break;
    case 0x1b:
        world.gravity -= 50;
        break;
    }
    keys[0] = 0;
}

// One step towards the car's current reference vertex and axes (the first
// one after a reset starts there).
void CamFilter::step(Car &car, uint16_t camera_pt, bool up_bias)
{
    const float k = up_bias ? CAM_FILTER_F2 : CAM_FILTER_F1;
    Vec3f p = tiles(car.points[camera_pt].pos);
    // Car::axis_x and axis_y (physics.cpp) in float, from the exact
    // differences of the body vertices 4..7: to the right, and to the front
    // (axis_y, (4 - 6) + (5 - 7), points to the back: here it is reversed)
    const CarVertex *v = car.vertices();
    Vec3f r = delta(v[7].pos, v[6].pos).normalized();
    Vec3f f = (delta(v[6].pos, v[4].pos) + delta(v[7].pos, v[5].pos)).normalized();
    Vec3f u = f.cross(r);                               // unit-sized: the bias below is in those units
    if (up_bias)
        u.z += CAM_UP_BIAS_F2;
    u = u.normalized();

    if (!ready) {
        *this = { true, p, tiles(car.points[camera_pt].vel), f, u };
        return;
    }
    // the position: first moved with the reference vertex's velocity (what
    // physics added to it this tick), itself filtered, then filtered; plain
    // IIR would trail behind by about v (1 - k) / k
    vel = vel.toward(tiles(car.points[camera_pt].vel), CAM_FILTER_VEL);
    pos = (pos + vel).toward(p, CAM_FILTER_POS);
    fwd = fwd.toward(f, k).normalized();
    up = up.toward(u, k).normalized();
}

// After each physics tick (120 Hz, two or so per frame): the state of the
// game at that tick, for what needs more than one sample per frame.  Here:
// one step of the internal camera's filter, for the car it is on.
void gl_tick()
{
    int ci = world.player_car[0];
    if (cam_internal() && carros[ci].id >= 0)
        cam_filter.step(car_get(ci), carros[ci].camera_pt, cam_mode & CAM_UP);
}

void gl_resize(int width, int height)
{
    canvas_width = width;
    canvas_height = height;
    rzSetSize(ctx, width, height);
}

void gl_frame(float frames)
{
    profPhase("game");
    game_keys();
    engine_sound(world.player_car[0], 0);      // what draw_view does for the sound

    if(broke_some_ice){
        rzUpdateTerrain(ctx);
        broke_some_ice = 0;
    }
    
    updateCars();
    updateSprites();
    updatePuffs(frames);
    updateCamDists(frames);
    if (fog_changed)
        apply_fog();
    // the field of view (FOV_*): the chase camera's by the speed of its vertex
    if (free_cam) {
        fov_target = FOV_DEFAULT;
    } else if (cam_internal()) {
        fov_target = FOV_INTERNAL;
    } else if (cam_mode == RZ_CAMERA_FOLLOW) {
        int ci = world.player_car[0];
        float speed = tiles(car_get(ci).points[carros[ci].camera_pt].vel).length();
        float spdd = std::clamp((speed - FOV_SLOW_SPEED) / (FOV_FAST_SPEED - FOV_SLOW_SPEED), 0.0f, 1.0f);
        fov_target = FOV_SLOW + (FOV_FAST - FOV_SLOW) * spdd * spdd;
    } else {
        fov_target = FOV_DEFAULT;
    }
    fov_current += (fov_target - fov_current) * (1 - std::pow(1 - FOV_FILTER, frames));  // FOV_FILTER a 60 Hz
    rzSetCameraFov(ctx, fov_current);
    if (cam_internal()) {
        // the filtered axes (gl_tick) of the car the camera is on
        const CamFilter &c = cam_filter;
        if (c.ready) {
            RzVertex f = rz(c.fwd), u = rz(c.up);
            rzSetCameraInternalAxes(ctx, &f, &u);
        }
    }

    rzRender(ctx, frames);

    profPhase("game");
    draw_texts();
}

void gl_free_camera(bool on, const float eye[3], const float forward[3])
{
    if (on) {
        RzVertex e = { eye[0], eye[1], eye[2] }, f = { forward[0], forward[1], forward[2] };
        rzSetCameraFree(ctx, &e, &f);
        rzSetCamera(ctx, RZ_CAMERA_FREE);
    } else if (free_cam) {
        rzSetCamera(ctx, cam_mode & 0x0f);
        cam_filter.ready = false;
    }
    free_cam = on;
}

// The checkpoint editor's view: the fog as far as the library goes (150
// tiles), to see the map from up high, and no terrain past its edge (where
// the map ends is seen); off, the draw distance's fog and the terrain again.
void gl_editor_view(bool on)
{
    if (on)
        rzSetFog(ctx, 100, 150);
    else
        fog_changed = true;
    rzSetSkirt(ctx, !on);
}

void gl_set_decals(const RzDecal *decals, int count)
{
    rzSetObjectDecals(ctx, decals, count);
}

// The vapour at the foot of the page's checkpoints (gl_smoke_rings): puffs,
// each its own time, around each ring's circle, that rise a little out of it,
// sink to the ground and spread out from it.  Where they start is worked out
// when the rings come; each frame, where they are, to the library as smoke
// sprites of its own (rzSetMarkerSprites), with the frame's time: drawn and
// sorted with the cars' smoke.  A puff keeps its place in the list (where
// its picture's loop starts); an invisible one goes with no alpha.
constexpr int MAX_PUFFS = 256;                      // rzSetMarkerSprites' maximum
constexpr float PUFF_NEAR0 = 1.0f, PUFF_NEAR1 = 3.0f;   // tiles from the camera: none nearer, whole from the second
constexpr float HEIGHT_SCALE = 16.0f / 256.0f;      // as rzSetTerrainScale in gl_start
struct Puff { float x, ground, y, out_x, out_y, seed, alpha; };
static Puff puffs[MAX_PUFFS];
static int n_puffs = 0;
static unsigned puff_rgb = 0xFFFFFF;
static bool puffs_sent = false;                     // the library has some
static double puff_time = 0;                        // seconds, by the frames

// The ground's height (tiles) at (x, y), on the library's triangles: each
// quad split along its (1, 0)-(0, 1) diagonal (as checkpoints.js's groundHeight)
static float ground_height(float x, float y)
{
    const uint8_t *h = heightmap();
    x = std::clamp(x, 0.0f, 254.9999f);
    y = std::clamp(y, 0.0f, 254.9999f);
    const int ix = (int)x, iy = (int)y, i = iy * 256 + ix;
    const float fx = x - ix, fy = y - iy;
    const float h00 = h[i], h10 = h[i + 1], h01 = h[i + 256], h11 = h[i + 257];
    const float v = fx + fy <= 1 ? h00 + (h10 - h00) * fx + (h01 - h00) * fy
                                 : h11 + (h01 - h11) * (1 - fx) + (h10 - h11) * (1 - fy);
    return v * HEIGHT_SCALE;
}

void gl_smoke_rings(const SmokeRing *rings, int count, float spacing, unsigned rgb)
{
    n_puffs = 0;
    puff_rgb = rgb & 0xFFFFFF;
    if (!(spacing > 0.05f))
        spacing = 0.05f;
    for (int k = 0; k < count && n_puffs < MAX_PUFFS; k++) {
        const SmokeRing &r = rings[k];
        const float radius = r.d * 0.5f;
        const int around = std::max(6, (int)std::lround(2 * M_PI * radius / spacing));
        for (int i = 0; i < around && n_puffs < MAX_PUFFS; i++) {
            const float a = (i + 0.5f) / around * 2 * (float)M_PI, ox = std::cos(a), oy = std::sin(a);
            const float x = r.x + ox * radius, y = r.y + oy * radius;
            puffs[n_puffs++] = { x, ground_height(x, y), y, ox, oy, std::fmod(i * 0.618034f, 1.0f), r.alpha };
        }
    }
}

static float smooth_step(float e0, float e1, float v)
{
    const float t = std::clamp((v - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

static void updatePuffs(float frames)
{
    puff_time += frames / 60.0;
    if (!n_puffs) {
        if (puffs_sent)
            rzSetMarkerSprites(ctx, nullptr, 0, 0);
        puffs_sent = false;
        return;
    }
    float view[RZ_VIEW_FLOATS];                     // the last frame's camera: for the fade next to it
    rzGetView(ctx, view);
    const float ex = view[16], eh = view[17], ey = view[18];
    const float time = (float)std::fmod(puff_time, 1000.0);   // float precision; the loop: 10/3 s
    RzSprite spr[MAX_PUFFS];
    for (int k = 0; k < n_puffs; k++) {
        const Puff &p = puffs[k];
        const float t = std::fmod(time * 0.3f + p.seed, 1.0f);
        const float h = 1.2f + (0.12f - 1.2f) * smooth_step(0, 0.45f, t);   // down to the ground in the first half...
        const float r = 0.15f * t + 1.4f * smooth_step(0.25f, 1, t);       // ...then away along it
        const float x = p.x + p.out_x * r + std::sin(p.seed * 40 + time) * 0.08f;
        const float y = p.y + p.out_y * r + std::cos(p.seed * 57 + time) * 0.08f;
        const float z = p.ground + h;
        const float near = smooth_step(PUFF_NEAR0, PUFF_NEAR1, std::hypot(x - ex, z - eh, y - ey));
        const float opacity = std::sin((float)M_PI * t) * 0.55f * near * p.alpha;
        spr[k] = {};
        spr[k].x = x;
        spr[k].y = y;
        spr[k].z = z;
        spr[k].size = 2 * (0.3f + 0.8f * t);       // diameter
        spr[k].opacity = opacity < 0.004f ? 0 : opacity;
        spr[k].type = RZ_SPRITE_SMOKE;
    }
    rzSetMarkerSprites(ctx, spr, n_puffs, puff_rgb);
    puffs_sent = true;
}

const float *gl_view()
{
    static float view[RZ_VIEW_FLOATS];
    rzGetView(ctx, view);
    return view;
}

void gl_stop()
{
    rzDestroy(ctx);
    n_puffs = 0;
    puffs_sent = false;
    for(int i = 0; i < 5; i++){
        carros[i].id = -1;
    }
}

static void updateCars(){
    for(int ci = 0; ci< 5 ; ci++){
        int id = carros[ci].id;
        if(id < 0){
            continue;
        }

        int n = carros[ci].n_points;
        Car &car = car_get(ci);

        RzVertex ptrs[n];

        for(int i =0; i< n; i++){
            ptrs[i] = rz(tiles(car.points[i].pos));
        }
        // the reference vertex (where the camera is): filtered, see gl_tick;
        // most cars do not use it for any polygon
        if (cam_internal() && cam_filter.ready && ci == world.player_car[0])
            ptrs[carros[ci].camera_pt] = rz(cam_filter.pos);

        // the steering latched for the tick (what the game draws, see
        // steered_axle): an Angle, 0x10000 a turn, positive to the right;
        // rz takes radians, positive to the left
        float steering = (float)car.steer_used.raw * (-6.28318531f / 65536.0f);
        rzUpdateObjectWheels(ctx, id, steering);

        // in theory the value should be 2, but it doesnt feel right
        // 1.4 doesnt feel right either, but who cares
        float spd[4];
        for (int w = 0; w < 4; w++) {
            // the physics keeps a speed per vertex, and only for 0..3
            uint16_t hub = carros[ci].wheel_pt[w];
            spd[w] = hub < 4 && !web_paused() ? F_8_24(car.wheel_speed[hub]) * 1.4f : 0.0f;   // paused: still
        }
        rzSetObjectWheelSpin(ctx, id, spd);

        rzUpdateObjectVertices(ctx, id, ptrs);
    }
}

static void loadCar(int i){
    auto car = car_get(i);
    carros[i].n_points = car.points.size();

    int idCar;
    rzCreateObject(ctx, carros[i].n_points, &idCar);
    carros[i].id = idCar;
    carros[i].camera_pt = car.ref_index;
    cam_filter.ready = false;

    int32_t size;
    const uint8_t *pcx = car.skin.empty() ? nullptr : web_file(car_pcx_name(i), &size);
    if(pcx){
        rzLoadObjectTexture(ctx, idCar, pcx, size);
    }

    int wi = 0;

    for (const auto &o : car.model_ops){
        if(o.op == 4){ //flat polygon
            auto color = o.word & 0xff;
            auto pts = o.outline;

            int n = pts.size();
            uint16_t idxs[n];
            int flag = 0;

            for(int i = 0; i < n; i++){
                int v = pts[i].point;
                flag |= v & 1;
                idxs[i] = v >> 1;
            }

            if(flag){
                //shadow polygon, we dont need that
                continue;
            }

            if(isLine(idxs, n)){
                rzAddObjectLine(ctx, idCar, idxs[0], idxs[1], 0.006f, color);
                continue;
            }

            if(color >= 240){
                int tone = color & 0xf;
                if(color == 240){
                    //special case, all the known cars use the 0 value
                    //4..10 looked the nicest to me, but its a matter of taste
                    tone = 6;
                }
                rzAddObjectTranslucentPolygon(ctx, idCar, idxs, n, tone);
            }else{
                rzAddObjectPolygon(ctx, idCar, idxs, n, color);
            }

            continue;
        }
        if(o.op == 8){ //OP_TEXTURED
            auto pts = o.outline;

            int n = pts.size();

            RzTexVertex vtx[n];

            for(int i =0; i < n;i++){
                auto v = pts[i];
                TexCoord attr = { v.attr.a, v.attr.b };
                
                vtx[i].index = v.point >> 1;
                F_UV(vtx[i].u, vtx[i].v, attr);                
            }
            
            rzAddObjectTexturedPolygon(ctx, idCar, vtx, n);
            continue;
        }
        if(o.op == 6 || o.op == 7){ //OP_SHADED, OP_SHADED_TAB: a palette index per corner
            // the shade is 8.8, the colour its high byte (raster.cpp,
            // draw_shaded); the original interpolated the index, which
            // walks through unrelated colours: here the colours are
            // interpolated, in RGB.  OP_SHADED_TAB: shade = word of a table
            // in car_proj + base (car_draw.cpp, shade_tab), never written
            // by the known cars: 0, so the base
            auto pts = o.outline;
            int n = pts.size();
            uint16_t idxs[n];
            uint8_t shades[n];
            int flag = 0;
            for(int i = 0; i < n; i++){
                int v = pts[i].point;
                flag |= v & 1;
                idxs[i] = v >> 1;
                shades[i] = (uint16_t)(o.op == 6 ? pts[i].attr.a : o.word) >> 8;
            }
            if(flag){
                //shadow polygon, as in the flat ones
                continue;
            }
            rzAddObjectShadedPolygon(ctx, idCar, idxs, shades, n);
            continue;
        }
        if(o.op == 10){
            //will be actually handled below
            wi++;
            continue;
        }

        //printf("unhandled: %d\n", o.op);
    }

    if(wi == 4){
        RzWheel wee[4] = {0};

        int widx = 0;
        RzWheelFace f, b;
        for (const auto &w : car.model_ops){
            if(w.op != 10){
                continue;
            }
            auto pi = w.p[0] >> 1;
            auto p = car_get(i).points[pi];

            wee[widx].hubVertex = pi;
            carros[i].wheel_pt[widx] = pi;
            wee[widx].front = p.wheel != 1;
            // radius: the point's against the ground (where the tyre touches), in
            // map units, 256 a tile: 2 * radius / 256, but over 127, a hair
            // bigger, so the tyre sinks into the ground rather than float
            wee[widx].diameter = (float)p.radius / 127.0f;

            if(widx == 0){
                F_UV(f.u0, f.v0, w.views[0].uv[0]);
                F_UV(f.u1, f.v1, w.views[0].uv[2]);
                
                F_UV(b.u0, b.v0, w.views[8].uv[0]);
                F_UV(b.u1, b.v1, w.views[8].uv[2]);
            }
            
            widx++;
        }

        rzSetObjectWheels(ctx, idCar, wee);
        rzSetObjectWheelFaces(ctx, idCar, &f, &b);
    }else{
        printf("WAT? %d wheels? HOW?\n", wi);
    }
}

static int isLine(uint16_t vertx[], int n){
    //checks if its a polygon with only 2 distinct vertices
    uint8_t z[256] = {0};
    for(int i = 0;i < n;i++){
        auto v = vertx[i];
        z[v] = 1;
    }
    int cnt = 0;
    for(size_t i = 0;i < sizeof(z);i++){
        cnt += z[i];
    }
    return cnt == 2;
}

static void updateSprites(){
    auto n_sprites = world.particle_count;

    RzSprite spr[256];

    for(int i = 0; i < n_sprites && i < 256; i++){
        auto s = world.particles[i];
        auto ds = &spr[i];
        
        ds[0] = {
            .x = F_8_24(s.pos.x.raw),
            .y = F_8_24(s.pos.y.raw),
            .z = F_8_24(s.pos.z.raw),
        };

        //the game always sets the lifetime to 0x64 (100 in decimal)
        //so we make the size inversely proportional to the lifetime, to make the particle expand
        //110 so they begin visible and not 0 size
        int sz = 110 - s.life;

        if(smoke_quad_of_kind[(uint8_t)s.kind >> 4] != 0){ // not the smoke puff
            ds->type = RZ_SPRITE_DEBRIS;
            ds->opacity = 1.0f;
            ds->color = s.kind;
            if(s.life < 32){
                float o = (float)s.life * 0.03125f;
                ds->opacity = o;
            }
        } else {
            ds->type = RZ_SPRITE_SMOKE;
            ds->opacity = 0.8f;
            if(s.life < 50){
                float o = (float)s.life * 0.016f;
                ds->opacity = o;
            }
        }

        ds->size = (float)sz * 0.005f;
        ds->z += ds->size * 0.3f; //add a small amount to z proportional to the size, so the dont spawn buried
    }

    rzSetSprites(ctx,spr,n_sprites);
}

// 0.04 tiles per frame of 60 Hz while the key is held: frames of them
static void updateCamDists(float frames){
    static float camD = 3.0f;
    static float camH = 1.0f;
    const float step = 0.04f * frames;

    if((keys[78] & 0x80) == 0){//plus
        camH += step;
        camH = fminf(camH, 12.0f);
    }else if((keys[74] & 0x80) == 0){ //minus
        camH -= step;
        camH = fmaxf(camH, 0.5f);
    }else if((keys[53] & 0x80) == 0){  // /
        camD += step;
        camD = fminf(camD, 10.0f);
    }else if((keys[55] & 0x80) == 0){ //asterisk
        camD -= step;
        camD = fmaxf(camD, 0.5f);
    } else{
        return;
    }

    rzSetCameraFollow(ctx, camD, camH, 0.08f);
}
