// Implementation of the C interface (WebGL 2, on the page's canvas). The allocations and
// uploads to the GPU happen at creation and in the loading functions; rzRender does not allocate.

#include <cmath>
#include <cstring>

#include "rz_internal.h"

using namespace rz;

namespace {

bool isPositiveFinite(float v) {
    return v > 0.0f && v < 3.0e38f;
}

void setSize(RzContext* ctx, int32_t width, int32_t height) {
    constexpr float degToRad = kPi / 180.0f;
    const float focal = 1.0f / tanf(ctx->fovY * 0.5f * degToRad);
    ctx->width  = width;
    ctx->height = height;
    ctx->focalY = focal;
    ctx->focalX = focal * float(height) / float(width);
}

// Background colour in float from the index and the atlas's palette; with no index
// or no atlas, the default colour.
void updateBackgroundColor(RzContext* ctx) {
    if (ctx->backgroundIndex < 0 || !ctx->hasAtlasPalette) {
        ctx->backgroundR = kBackgroundR;
        ctx->backgroundG = kBackgroundG;
        ctx->backgroundB = kBackgroundB;
        return;
    }
    constexpr float inv255 = 1.0f / 255.0f;
    const uint8_t* rgb = ctx->atlasPalette + ctx->backgroundIndex * 3;
    ctx->backgroundR = float(rgb[0]) * inv255;
    ctx->backgroundG = float(rgb[1]) * inv255;
    ctx->backgroundB = float(rgb[2]) * inv255;
}

// A canvas size that will do
bool validSize(int32_t width, int32_t height) {
    return width >= 1 && height >= 1 && width <= kMaxWindowSize && height <= kMaxWindowSize;
}

// Error of the last rzCreate that failed (there is no context to keep it in);
// returned by rzGetError(NULL).
int32_t     g_createError = RZ_OK;
const char* g_createErrorFunction = nullptr;

int32_t recordCreateError(const char* function, int32_t err) {
    if (err != RZ_OK) {
        g_createError = err;
        g_createErrorFunction = function;
    }
    return err;
}

} // namespace

extern "C" {

int32_t rzGetError(RzContext* ctx, const char** outFunction) {
    int32_t err;
    const char* function;
    if (ctx) {
        err = ctx->firstError;
        function = ctx->firstErrorFunction;
        ctx->firstError = RZ_OK;
        ctx->firstErrorFunction = nullptr;
        ctx->errorCount = 0;
    } else if (g_createError != RZ_OK) {
        err = g_createError;
        function = g_createErrorFunction;
        g_createError = RZ_OK;
        g_createErrorFunction = nullptr;
    } else {
        err = RZ_ERR_INVALID_ARG;      // null context with no creation failure recorded
        function = nullptr;
    }
    if (outFunction) *outFunction = function;
    return err;
}

int32_t rzCreate(int32_t width, int32_t height, int32_t shadowSize, int32_t cascades, float reach,
                 RzContext** outCtx) {
    if (!outCtx) return recordCreateError("rzCreate", RZ_ERR_INVALID_ARG);
    *outCtx = nullptr;
    if (!validSize(width, height)) return recordCreateError("rzCreate", RZ_ERR_SIZE);
    if (shadowSize == 0) shadowSize = kShadowMapSize;
    if (shadowSize < 256 || shadowSize > 4096 || (shadowSize & (shadowSize - 1)) || (cascades != 1 && cascades != 3) ||
        (cascades == 1 && !(reach >= 1.0f && reach <= 60.0f)))               // catches NaN
        return recordCreateError("rzCreate", RZ_ERR_INVALID_ARG);
    if (!canvasContext()) return recordCreateError("rzCreate", RZ_ERR_GL);

    RzContext* ctx = new RzContext;     // defaults in the members' initialisers
    ctx->shadowSize = shadowSize;       // asked for; createShadowMaps limits it to the driver
    ctx->cascades   = cascades;
    ctx->shadowReach = cascades == 1 ? reach : kCascadeSplit1;
    setSize(ctx, width, height);
    updateTerrainBounds(ctx);
    if (!createRenderer(ctx)) {
        rzDestroy(ctx);
        return recordCreateError("rzCreate", RZ_ERR_GL);
    }
    *outCtx = ctx;
    return RZ_OK;
}

void rzDestroy(RzContext* ctx) {
    if (!ctx) return;
    destroyAllObjects(ctx);
    destroyRenderer(ctx);
    delete ctx;
}

int32_t rzSetHeightmap(RzContext* ctx, const uint8_t* data,
                       int32_t width, int32_t height) {
    if (!ctx || !data) return recordError(ctx, "rzSetHeightmap", RZ_ERR_INVALID_ARG);
    if (width != kGridSize || height != kGridSize) return recordError(ctx, "rzSetHeightmap", RZ_ERR_SIZE);

    ctx->heights.assign(data, data + kVertexCount);
    ctx->heightSource = data;                  // read again by rzUpdateTerrain
    updateTerrainBounds(ctx);
    return recordError(ctx, "rzSetHeightmap", buildTerrainMesh(ctx) ? RZ_OK : RZ_ERR_GL);
}

int32_t rzSetTerrainScale(RzContext* ctx,
                          float cellSize, float heightScale) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    if (!isPositiveFinite(cellSize) || !isPositiveFinite(heightScale)) return recordError(ctx, "rzSetTerrainScale", RZ_ERR_INVALID_ARG);
    ctx->cellSize    = cellSize;
    ctx->heightScale = heightScale;
    updateTerrainBounds(ctx);
    if (ctx->hasTerrain()) {          // positions and lighting depend on the scale
        if (!buildTerrainMesh(ctx)) return recordError(ctx, "rzSetTerrainScale", RZ_ERR_GL);
    }
    return RZ_OK;
}

int32_t rzLoadTileAtlas(RzContext* ctx, const uint8_t* pcx, int32_t size) {
    if (!ctx || !pcx) return recordError(ctx, "rzLoadTileAtlas", RZ_ERR_INVALID_ARG);

    // Decodes everything before touching the texture: if the file fails, the previous atlas stays.
    // Only the top left corner, 256x256
    PcxImage img;
    int32_t err = decodePcx(pcx, size, img);
    if (err == RZ_OK && (img.width < kAtlasSize || img.height < kAtlasSize)) err = RZ_ERR_SIZE;
    if (err != RZ_OK) return recordError(ctx, "rzLoadTileAtlas", err);
    std::vector<uint8_t> indices(size_t(kAtlasSize) * kAtlasSize);
    for (int32_t y = 0; y < kAtlasSize; ++y)
        std::memcpy(indices.data() + y * kAtlasSize, img.pixels.data() + size_t(y) * size_t(img.width), size_t(kAtlasSize));
    const uint8_t* paletteRGB = img.palette.data();
    for (int32_t b = 0; b < kMaxTiles; ++b) {         // each block's transparency (the terrain's split)
        int32_t holes = 0;
        const int32_t bx = (b % (kAtlasSize / kTileSize)) * kTileSize, by = (b / (kAtlasSize / kTileSize)) * kTileSize;
        for (int32_t y = 0; y < kTileSize; ++y)
            for (int32_t x = 0; x < kTileSize; ++x)
                holes += indices[size_t(by + y) * kAtlasSize + size_t(bx + x)] == kTransparentIndex;
        ctx->blockClass[b] = holes == 0 ? kBlockOpaque : holes == kTileSize * kTileSize ? kBlockEmpty : kBlockHoles;
    }
    ctx->splitDirty = true;

    // 256 blocks x (256 + 64 + 16 + 4 + 1) texels, by level; temporary, for loading
    constexpr int32_t kTexels = kMaxTiles * 341;
    std::vector<uint32_t> tiles(kTexels);
    buildAtlasLevels(tiles.data(), indices.data(), paletteRGB);

    if (!ctx->atlasTex) glGenTextures(1, &ctx->atlasTex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, ctx->atlasTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    constexpr int32_t kLevelOffset[kMipLevels] = { 0, 256, 320, 336, 340 };
    for (int32_t level = 0; level < kMipLevels; ++level) {
        const int32_t side = kTileSize >> level;
        glTexImage3D(GL_TEXTURE_2D_ARRAY, level, GL_RGBA8, side, side, kMaxTiles, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, tiles.data() + kMaxTiles * kLevelOffset[level]);
    }
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, kMipLevels - 1);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    // fixed filter: magnification nearest; minification nearest in the level, linear between levels
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    if (glGetError() != GL_NO_ERROR) return recordError(ctx, "rzLoadTileAtlas", RZ_ERR_GL);
    ctx->hasAtlas = true;
    setSpritePalette(ctx, paletteRGB);                // sprites: the game's palette
    std::memcpy(ctx->atlasPalette, paletteRGB, sizeof(ctx->atlasPalette));
    ctx->hasAtlasPalette = true;
    markObjectsDirty(ctx);                            // the solid colours with no palette of their own
    updateBackgroundColor(ctx);                       // background: an index in this palette
    return RZ_OK;
}

int32_t rzSetTileMap(RzContext* ctx, const uint8_t* data,
                     int32_t width, int32_t height) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    if (!data) {
        ctx->hasTileMap = false;     // the mesh keeps the blocks; they just stop being used
        ctx->tileSource = nullptr;
        return RZ_OK;
    }
    if (width != kGridSize || height != kGridSize) return recordError(ctx, "rzSetTileMap", RZ_ERR_SIZE);

    ctx->tileMap.assign(data, data + kVertexCount);
    ctx->tileSource = data;          // read again by rzUpdateTerrain
    ctx->hasTileMap = true;
    if (ctx->hasTerrain()) {          // the block goes in the vertex (relief and shadow stay)
        if (!rebuildTerrainTiles(ctx)) return recordError(ctx, "rzSetTileMap", RZ_ERR_GL);
    }
    return RZ_OK;
}

int32_t rzUpdateTerrain(RzContext* ctx) {
    if (!ctx || !ctx->hasTerrain() || !ctx->heightSource) return recordError(ctx, "rzUpdateTerrain", RZ_ERR_INVALID_ARG);
    return recordError(ctx, "rzUpdateTerrain", updateTerrain(ctx) ? RZ_OK : RZ_ERR_GL);
}

int32_t rzSetBackgroundColor(RzContext* ctx, uint8_t paletteIndex) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    ctx->backgroundIndex = paletteIndex;
    updateBackgroundColor(ctx);
    return RZ_OK;
}

int32_t rzSetFog(RzContext* ctx, float start, float end) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    if (!(start >= 0.0f && start < end && end <= kFogMaxEnd)) return recordError(ctx, "rzSetFog", RZ_ERR_INVALID_ARG);   // catches NaN
    ctx->fogStart = start;     // only values: uniforms, far plane and culling read them in rzRender
    ctx->fogEnd   = end;
    return RZ_OK;
}

int32_t rzSetSkirt(RzContext* ctx, int32_t on) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    ctx->skirtOn = on != 0;
    return RZ_OK;
}

int32_t rzSetCameraTarget(RzContext* ctx, int32_t id, int32_t vertex) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    if (id < 0) {
        ctx->cameraTargetObject = -1;
        return RZ_OK;
    }
    if (id >= int32_t(ctx->objects.size()) || !ctx->objects[id].alive ||
        vertex < 0 || vertex >= ctx->objects[id].vertexCount()) {
        return recordError(ctx, "rzSetCameraTarget", RZ_ERR_INVALID_ARG);
    }
    // Another target: following one, the camera goes to the new one (rz_camera.cpp);
    // coming from the overview, it starts right behind it
    if (id != ctx->cameraTargetObject) ctx->retargetPending = ctx->followInitialized;
    ctx->cameraTargetObject = id;
    ctx->cameraTargetVertex = vertex;
    return RZ_OK;
}

int32_t rzSetCamera(RzContext* ctx, int32_t mode) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    if (mode < RZ_CAMERA_FOLLOW || mode > RZ_CAMERA_FREE) return recordError(ctx, "rzSetCamera", RZ_ERR_INVALID_ARG);
    ctx->cameraMode = mode;
    return RZ_OK;
}

int32_t rzSetCameraInternalAxes(RzContext* ctx, const RzVertex* forward,
                                const RzVertex* up) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    if (!forward || !up) return recordError(ctx, "rzSetCameraInternalAxes", RZ_ERR_INVALID_ARG);
    // The legacy's axes (column, row, up) -> world (x, y up, z)
    Vec3 f = { forward->x, forward->z, forward->y };
    Vec3 u = { up->x, up->z, up->y };
    const float lf = sqrtf(dot(f, f));
    const float lu0 = sqrtf(dot(u, u));
    if (!(lf > 1.0e-12f && lf < 1.0e30f) || !(lu0 > 1.0e-12f && lu0 < 1.0e30f)) {
        return recordError(ctx, "rzSetCameraInternalAxes", RZ_ERR_INVALID_ARG);   // null or NaN
    }
    f = { f.x / lf, f.y / lf, f.z / lf };
    const float along = dot(u, f);                     // up perpendicular to forward
    u = { u.x - f.x * along, u.y - f.y * along, u.z - f.z * along };
    const float lu = sqrtf(dot(u, u));
    if (!(lu > 1.0e-6f * lu0)) return recordError(ctx, "rzSetCameraInternalAxes", RZ_ERR_INVALID_ARG);   // parallel
    u = { u.x / lu, u.y / lu, u.z / lu };
    ctx->internalForward = f;
    ctx->internalUp      = u;
    ctx->internalValid   = true;
    return RZ_OK;
}

int32_t rzSetObjectDecals(RzContext* ctx, const RzDecal* decals, int32_t count) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    if (count < 0 || (count > 0 && !decals)) return recordError(ctx, "rzSetObjectDecals", RZ_ERR_INVALID_ARG);
    if (count > RZ_MAX_DECALS) return recordError(ctx, "rzSetObjectDecals", RZ_ERR_SIZE);
    for (int32_t i = 0; i < count; ++i) {
        const RzDecal& d = decals[i];
        const float v[] = { d.x, d.y, d.radius, d.alpha, d.r, d.g, d.b };
        for (float f : v)
            if (!(fabsf(f) < 1.0e6f)) return recordError(ctx, "rzSetObjectDecals", RZ_ERR_INVALID_ARG);   // NaN, infinity
        if (!(d.radius > 0.0f)) return recordError(ctx, "rzSetObjectDecals", RZ_ERR_INVALID_ARG);
    }
    const float cs = ctx->cellSize;
    for (int32_t i = 0; i < count; ++i) {
        const RzDecal& d = decals[i];
        float* p = ctx->decals + 4 * i;
        p[0] = d.x * cs; p[1] = d.y * cs; p[2] = d.radius * cs; p[3] = d.alpha;   // legacy -> world (x, z)
        float* c = ctx->decalColors + 3 * i;
        c[0] = d.r; c[1] = d.g; c[2] = d.b;
    }
    ctx->decalCount = count;
    return RZ_OK;
}

int32_t rzSetCameraFree(RzContext* ctx, const RzVertex* eye, const RzVertex* forward) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    if (!eye || !forward) return recordError(ctx, "rzSetCameraFree", RZ_ERR_INVALID_ARG);
    const float cs = ctx->cellSize;
    const Vec3 e = { eye->x * cs, eye->z * cs, eye->y * cs };         // legacy -> world
    Vec3 f = { forward->x, forward->z, forward->y };
    const float lf = sqrtf(dot(f, f));
    if (!(lf > 1.0e-12f && lf < 1.0e30f) || !(fabsf(e.x) < 1.0e6f && fabsf(e.y) < 1.0e6f && fabsf(e.z) < 1.0e6f))
        return recordError(ctx, "rzSetCameraFree", RZ_ERR_INVALID_ARG);   // null, NaN or too far
    f = { f.x / lf, f.y / lf, f.z / lf };
    if (fabsf(f.y) > 0.9999f) return recordError(ctx, "rzSetCameraFree", RZ_ERR_INVALID_ARG);   // vertical
    ctx->freeEye = e;
    ctx->freeForward = f;
    ctx->freeValid = true;
    return RZ_OK;
}

int32_t rzGetView(const RzContext* ctx, float* out) {
    if (!ctx || !out) return RZ_ERR_INVALID_ARG;
    for (int32_t i = 0; i < RZ_VIEW_FLOATS; ++i) out[i] = 0.0f;
    if (!ctx->camHasLast) return RZ_OK;
    for (int32_t c = 0; c < 4; ++c)
        for (int32_t r = 0; r < 4; ++r) out[c * 4 + r] = ctx->lastViewProj[r, c];
    const Vec3 v[] = { ctx->eyePos, ctx->camForward };
    for (int32_t k = 0; k < 2; ++k) {
        out[16 + 3 * k] = v[k].x; out[17 + 3 * k] = v[k].y; out[18 + 3 * k] = v[k].z;
    }
    out[22] = ctx->fogOn ? 1.0f : 0.0f;
    out[23] = ctx->fogOrigin.x; out[24] = ctx->fogOrigin.y; out[25] = ctx->fogOrigin.z;
    out[26] = ctx->fogNear;     out[27] = ctx->fogFar;
    out[28] = ctx->backgroundR; out[29] = ctx->backgroundG; out[30] = ctx->backgroundB;
    return RZ_OK;
}

int32_t rzSetCameraFov(RzContext* ctx, float degrees) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    if (!(degrees >= kFovYMin && degrees <= kFovYMax)) return recordError(ctx, "rzSetCameraFov", RZ_ERR_INVALID_ARG);   // catches NaN
    ctx->fovY = degrees;
    setSize(ctx, ctx->width, ctx->height);        // only the focal changes; from the next rzRender
    return RZ_OK;
}

int32_t rzSetCameraFollow(RzContext* ctx, float distance, float height,
                          float stiffness) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    if (!(distance > 0.0f) || !(height == height) || !(stiffness > 0.0f)) return recordError(ctx, "rzSetCameraFollow", RZ_ERR_INVALID_ARG);
    if (stiffness > 1.0f) stiffness = 1.0f;
    ctx->followDistance  = distance;
    ctx->followHeight    = height;
    ctx->followStiffness = stiffness;
    return RZ_OK;
}

int32_t rzSetSize(RzContext* ctx, int32_t width, int32_t height) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    if (!validSize(width, height)) return recordError(ctx, "rzSetSize", RZ_ERR_SIZE);
    setSize(ctx, width, height);                  // from the next rzRender
    return RZ_OK;
}

int32_t rzRender(RzContext* ctx, float frames) {
    if (!ctx) return RZ_ERR_INVALID_ARG;
    ctx->frameStep = frames > 0.0f ? (frames < 15.0f ? frames : 15.0f) : 0.0f;   // NaN too: 0
    renderFrame(ctx);           // no glGetError: in WebGL it waits for the GPU (only at loading)
    return RZ_OK;
}

} // extern "C"
