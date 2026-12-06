// Sprites (smoke, debris, splashing water): quads facing the camera.
//
// The legacy has a compact array (a sprite that dies makes the following
// ones move up a position), so there is no id: rzSetSprites gets the whole
// array and replaces the previous one. The renderer keeps no state per sprite.
// The host's own (rzSetMarkerSprites: the page's checkpoints, their puffs of
// smoke) are a second list, with a colour of the host's; both are sorted and
// drawn together.
//
// Each sprite: centre (tiles), diameter (tiles) and type.
//   Debris: colour index in the game's palette (that of the block atlas; with
//     no atlas, a grey ramp). The shape is a noise texture like Paint's
//     "spray" (kSpriteClicks clicks of dots near the centre), with
//     kSpriteFrames variations in an array texture; each sprite's picture
//     turns every kSpriteFrameTicks frames, offset by its position in its
//     list, so it does not look still.
//   Smoke: the same path, white (the markers': their colour) and unlit:
//     kSmokeFrames pictures after the debris' in the array texture, a loop of soft 3D value noise (buildSmokeFrames: x, y in
//     the disc, z the time) with the disc's edge smoothed; each sprite runs through
//     it every kSmokeFrameTicks frames, offset by its position in its list.
//     Alpha = picture x opacity.
//
// Drawing: after the glass (smoke in front of a glass does not come out
// tinted) and before the boundary wall. Ordinary alpha blending, sorted back
// to front on the CPU (up to kMaxSprites + kMaxMarkerSprites), writing neither depth nor the
// destination's alpha, no culling. Colour = palette x the light of a face
// pointing up (as the flat ground), with fog. Neither casts nor receives a shadow.
//
// Memory: the VBO (kMaxSprites instances, one per sprite: one glDrawArraysInstanced
// of 6 vertices, which the shader opens into the quad) and the work vectors are
// allocated when the context is created; rzSetSprites and the drawing do not allocate.

#include <algorithm>
#include <cmath>

#include "rz_internal.h"

namespace rz {

namespace {


uint32_t hashU32(uint32_t h) {
    h ^= h >> 16; h *= 0x7FEB352Du;
    h ^= h >> 15; h *= 0x846CA68Bu;
    return h ^ (h >> 16);
}

// "Spray" noise: kSpriteClicks clicks, each a cloud of uniform dots in a
// disc, with the click's centre drawn by lot near the middle. Alpha in
// four levels: outside the sprite's circle 0; inside, by the number of clicks
// that hit the pixel (kSpriteAlphaByHits: none, one, two or more).
// Mipmaps on the CPU (2x2 average of the alpha). One layer per picture.
void buildNoiseTexture(RzContext* ctx) {
    constexpr int32_t N = kSpriteNoiseSize;
    constexpr int32_t kLevels = 7;                         // 64 .. 1
    constexpr int32_t kLayers = kSpriteFrames + kSmokeFrames;   // the debris', then the smoke's
    std::vector<uint8_t> level0(size_t(N) * N * kLayers, 0);
    std::vector<uint8_t> hits(size_t(N) * N), hit(size_t(N) * N);
    uint32_t seed = 12345u;
    auto rnd = [&]() { seed = hashU32(seed + 0x9E3779B9u); return float(seed & 0xFFFFFFu) / 16777216.0f; };
    for (int32_t f = 0; f < kSpriteFrames; ++f) {
        std::fill(hits.begin(), hits.end(), uint8_t(0));
        for (int32_t click = 0; click < kSpriteClicks; ++click) {
            std::fill(hit.begin(), hit.end(), uint8_t(0));
            const float ca = rnd() * 2.0f * kPi, cr = rnd() * kSpriteClickJitter * N;
            const float cx = 0.5f * N + cosf(ca) * cr, cy = 0.5f * N + sinf(ca) * cr;
            const float radius = kSpriteClickRadius * N;
            for (int32_t d = 0; d < kSpriteDotsPerClick; ++d) {
                const float a = rnd() * 2.0f * kPi, r = sqrtf(rnd()) * radius;   // uniform in the disc
                const int32_t px = int32_t(cx + cosf(a) * r), py = int32_t(cy + sinf(a) * r);
                if (px >= 0 && px < N && py >= 0 && py < N) hit[py * N + px] = 1;
            }
            for (size_t i = 0; i < hits.size(); ++i) hits[i] = uint8_t(hits[i] + hit[i]);   // a click counts once
        }
        uint8_t* img = level0.data() + size_t(f) * N * N;
        for (int32_t y = 0; y < N; ++y) {
            for (int32_t x = 0; x < N; ++x) {
                const float dx = float(x) + 0.5f - 0.5f * N, dy = float(y) + 0.5f - 0.5f * N;
                if (dx * dx + dy * dy >= 0.25f * N * N) continue;          // outside the circle: 0
                const int32_t h = hits[y * N + x] < 2 ? hits[y * N + x] : 2;
                img[y * N + x] = kSpriteAlphaByHits[h];
            }
        }
    }
    buildSmokeFrames(level0.data() + size_t(kSpriteFrames) * N * N, N, kSmokeFrames);

    glGenTextures(1, &ctx->spriteNoiseTex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, ctx->spriteNoiseTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    std::vector<uint8_t> cur = level0, next;
    int32_t side = N;
    for (int32_t level = 0; level < kLevels; ++level) {
        glTexImage3D(GL_TEXTURE_2D_ARRAY, level, GL_R8, side, side, kLayers, 0,
                     GL_RED, GL_UNSIGNED_BYTE, cur.data());
        if (side == 1) break;
        const int32_t half = side / 2;
        next.assign(size_t(half) * half * kLayers, 0);
        for (int32_t f = 0; f < kLayers; ++f) {
            const uint8_t* s = cur.data() + size_t(f) * side * side;
            uint8_t* d = next.data() + size_t(f) * half * half;
            for (int32_t y = 0; y < half; ++y)
                for (int32_t x = 0; x < half; ++x)
                    d[y * half + x] = uint8_t((s[(2 * y) * side + 2 * x] + s[(2 * y) * side + 2 * x + 1] +
                                               s[(2 * y + 1) * side + 2 * x] + s[(2 * y + 1) * side + 2 * x + 1] + 2) / 4);
        }
        cur.swap(next);
        side = half;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, kLevels - 1);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);           // dots up close
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR); // soft from afar
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

} // namespace

// The sprites' palette: the atlas's (rzLoadTileAtlas); before it, a grey ramp.
// The light (a face pointing up, as the flat ground) is the shader's.
void setSpritePalette(RzContext* ctx, const uint8_t* paletteRGB) {
    for (uint32_t i = 0; i < 256; ++i) {
        ctx->spritePalette[i] = paletteRGB
            ? (uint32_t(paletteRGB[i * 3]) << 16) | (uint32_t(paletteRGB[i * 3 + 1]) << 8) | paletteRGB[i * 3 + 2]
            : i * 0x010101u;
    }
}

bool createSprites(RzContext* ctx) {
    SpriteProgram& p = ctx->spriteProgram;
    p.program = linkProgram("sprite.vert", "sprite.frag");
    if (!p.program) return false;
    p.viewProj = glGetUniformLocation(p.program, "uViewProj");
    p.right    = glGetUniformLocation(p.program, "uRight");
    p.up       = glGetUniformLocation(p.program, "uUp");
    p.noise    = glGetUniformLocation(p.program, "uNoise");
    initFogUniforms(p.program, p.fog);
    glUseProgram(p.program);
    initLightUniforms(p.program);
    glUniform1i(p.noise, 0);                      // texture unit 0

    ctx->sprites.reserve(kMaxSprites);
    ctx->markerSprites.reserve(kMaxMarkerSprites);
    ctx->spriteOrder.reserve(kMaxSprites + kMaxMarkerSprites);
    ctx->spriteStaging.resize(size_t(kMaxSprites + kMaxMarkerSprites));
    setSpritePalette(ctx, nullptr);
    buildNoiseTexture(ctx);

    glGenVertexArrays(1, &ctx->spriteVao);
    glGenBuffers(1, &ctx->spriteVbo);
    glBindVertexArray(ctx->spriteVao);
    glBindBuffer(GL_ARRAY_BUFFER, ctx->spriteVbo);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(ctx->spriteStaging.size() * sizeof(SpriteInstance)),
                 nullptr, GL_DYNAMIC_DRAW);
    // Everything per instance (divisor 1): one record per sprite
    const GLsizei stride = sizeof(SpriteInstance);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(0));   // centre + radius
    glVertexAttribIPointer(1, 2, GL_BYTE, stride,                                          // picture, type
                           reinterpret_cast<void*>(offsetof(SpriteInstance, frame)));
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride,                         // colour
                          reinterpret_cast<void*>(offsetof(SpriteInstance, color)));
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, stride,                                // opacity
                          reinterpret_cast<void*>(offsetof(SpriteInstance, opacity)));
    for (GLuint a = 0; a < 4; ++a) {
        glEnableVertexAttribArray(a);
        glVertexAttribDivisor(a, 1);
    }
    glBindVertexArray(0);
    return glGetError() == GL_NO_ERROR;
}

void destroySprites(RzContext* ctx) {
    if (ctx->spriteProgram.program) glDeleteProgram(ctx->spriteProgram.program);
    if (ctx->spriteVbo) glDeleteBuffers(1, &ctx->spriteVbo);
    if (ctx->spriteVao) glDeleteVertexArrays(1, &ctx->spriteVao);
    if (ctx->spriteNoiseTex) glDeleteTextures(1, &ctx->spriteNoiseTex);
}

// After the glass, before the wall
void drawSprites(RzContext* ctx, const Mat4& viewProj) {
    if (ctx->sprites.empty() && ctx->markerSprites.empty()) return;

    // Back to front order (depth along the camera's front), both lists
    // together; those with no opacity or entirely past the fog are left out
    const Vec3 eye = ctx->eyePos, fwd = ctx->camForward;
    const float reach = ctx->fogFar;
    ctx->spriteOrder.clear();
    for (const std::vector<Sprite>* list : { &ctx->sprites, &ctx->markerSprites }) {
        for (const Sprite& s : *list) {
            if (!(s.opacity > 0.0f)) continue;                // nothing to see
            const Vec3 d = s.center - eye;
            if (ctx->fogOn) {
                const Vec3 dFog = s.center - ctx->fogOrigin;
                const float lim = reach + s.radius;
                if (dot(dFog, dFog) > lim * lim) continue;
            }
            const float depth = dot(d, fwd);
            if (depth < -s.radius) continue;                  // all behind the eye
            ctx->spriteOrder.push_back({ depth, &s });
        }
    }
    if (ctx->spriteOrder.empty()) return;
    std::sort(ctx->spriteOrder.begin(), ctx->spriteOrder.end(),
              [](const SpriteKey& a, const SpriteKey& b) { return a.depth > b.depth; });

    // One record per sprite, in drawing order
    const uint32_t tick = uint32_t(ctx->frameTime) / uint32_t(kSpriteFrameTicks);
    const uint32_t smokeTick = uint32_t(ctx->frameTime) / uint32_t(kSmokeFrameTicks);
    SpriteInstance* v = ctx->spriteStaging.data();
    for (const SpriteKey& k : ctx->spriteOrder) {
        const Sprite& s = *k.sprite;
        const int8_t frame = s.type == RZ_SPRITE_SMOKE    // its own pictures (the shader: unlit)
            ? int8_t(kSpriteFrames + int32_t((smokeTick + s.phase * 3u) % uint32_t(kSmokeFrames)))
            : int8_t((tick + s.phase * 3u) % uint32_t(kSpriteFrames));
        *v++ = { s.center.x, s.center.y, s.center.z, s.radius, s.opacity, frame, int8_t(s.type), {}, s.color };
    }
    const GLsizei count = GLsizei(ctx->spriteOrder.size());
    glBindBuffer(GL_ARRAY_BUFFER, ctx->spriteVbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(size_t(count) * sizeof(SpriteInstance)),
                    ctx->spriteStaging.data());

    const SpriteProgram& p = ctx->spriteProgram;
    glUseProgram(p.program);
    setMatrix(p.viewProj, viewProj);
    glUniform3f(p.right, ctx->camRight.x, ctx->camRight.y, ctx->camRight.z);
    glUniform3f(p.up, ctx->camUp.x, ctx->camUp.y, ctx->camUp.z);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_ARRAY, ctx->spriteNoiseTex);
    bindFog(ctx, p.fog);

    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);   // the destination's alpha = reserved byte
    glDepthMask(GL_FALSE);
    glBindVertexArray(ctx->spriteVao);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 6, count);    // two triangles per sprite
    glDepthMask(GL_TRUE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_BLEND);
}

// Checks a list of the host's and converts it into out (nothing changes on an
// error): the colours of the palette (the game's smoke: white) with rgb < 0,
// or rgb for all of them
int32_t setSpriteList(RzContext* ctx, const char* fn, const RzSprite* sprites, int32_t count, int32_t max,
                      std::vector<Sprite>& out, int64_t rgb) {
    if (count < 0 || (count > 0 && !sprites)) return recordError(ctx, fn, RZ_ERR_INVALID_ARG);
    if (count > max) return recordError(ctx, fn, RZ_ERR_SIZE);
    for (int32_t i = 0; i < count; ++i) {
        const RzSprite& s = sprites[i];
        if (!(s.size > 0.0f && s.size < 1.0e6f)) return recordError(ctx, fn, RZ_ERR_INVALID_ARG);   // catches NaN
        if (!validCoord(s.x) || !validCoord(s.y) || !validCoord(s.z)) return recordError(ctx, fn, RZ_ERR_INVALID_ARG);
        if (s.type != RZ_SPRITE_DEBRIS && s.type != RZ_SPRITE_SMOKE) return recordError(ctx, fn, RZ_ERR_INVALID_ARG);
        if (!(s.opacity >= 0.0f && s.opacity < 1.0e6f)) return recordError(ctx, fn, RZ_ERR_INVALID_ARG);   // catches NaN
    }
    const float scale = ctx->cellSize;
    out.clear();                                               // capacity reserved: does not allocate
    for (int32_t i = 0; i < count; ++i) {
        const RzSprite& s = sprites[i];
        Sprite d;
        d.center  = { s.x * scale, s.z * scale, s.y * scale }; // (column, height, row)
        d.radius  = 0.5f * s.size * scale;
        d.type    = s.type;
        d.opacity = s.opacity;
        d.phase   = uint32_t(i);
        d.color   = rgb >= 0 ? uint32_t(rgb)
                  : s.type == RZ_SPRITE_SMOKE ? 0x00FFFFFFu
                  : ctx->spritePalette[s.color];
        out.push_back(d);
    }
    return RZ_OK;
}

} // namespace rz

using namespace rz;

extern "C" {

int32_t rzSetSprites(RzContext* ctx, const RzSprite* sprites, int32_t count) {
    if (!ctx) return recordError(ctx, "rzSetSprites", RZ_ERR_INVALID_ARG);
    return setSpriteList(ctx, "rzSetSprites", sprites, count, kMaxSprites, ctx->sprites, -1);
}

int32_t rzSetMarkerSprites(RzContext* ctx, const RzSprite* sprites, int32_t count, uint32_t rgb) {
    if (!ctx) return recordError(ctx, "rzSetMarkerSprites", RZ_ERR_INVALID_ARG);
    return setSpriteList(ctx, "rzSetMarkerSprites", sprites, count, kMaxMarkerSprites, ctx->markerSprites,
                         int64_t(rgb & 0x00FFFFFFu));
}

} // extern "C"
