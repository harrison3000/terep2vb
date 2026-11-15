// Sky: a triangle that covers the screen at the far end of the depth, drawn after
// everything opaque (only the pixels left uncovered run its shader). The base is
// the background colour (the fog's: the horizon blends into the terrain that
// fades into it); over it, the sun (light
// background) or the moon (dark background) in the light's direction, and
// discreet clouds on a high plane, in cells (slightly pixelated), drifting slowly,
// fading near the horizon. Each pixel's ray comes from the camera's basis and
// the focals (no matrix inversion).

#include "rz_internal.h"

namespace rz {

bool createSky(RzContext* ctx) {
    SkyProgram& s = ctx->skyProgram;
    s.program = linkProgram("sky.vert", "sky.frag");
    if (!s.program) return false;
    s.right   = glGetUniformLocation(s.program, "uRight");
    s.up      = glGetUniformLocation(s.program, "uUp");
    s.forward = glGetUniformLocation(s.program, "uForward");
    s.focal   = glGetUniformLocation(s.program, "uFocal");
    s.light   = glGetUniformLocation(s.program, "uLight");
    s.color   = glGetUniformLocation(s.program, "uColor");
    s.time    = glGetUniformLocation(s.program, "uTime");
    s.day     = glGetUniformLocation(s.program, "uDay");
    s.moonSide = glGetUniformLocation(s.program, "uMoonSide");
    s.moonTop  = glGetUniformLocation(s.program, "uMoonTop");
    glGenVertexArrays(1, &ctx->skyVao);           // no attributes: the corners come from gl_VertexID
    return glGetError() == GL_NO_ERROR;
}

void destroySky(RzContext* ctx) {
    if (ctx->skyProgram.program) glDeleteProgram(ctx->skyProgram.program);
    if (ctx->skyVao) glDeleteVertexArrays(1, &ctx->skyVao);
}

// After the opaque passes, before the translucent ones: the triangle is at depth 1,
// the cleared value, so with GL_LEQUAL it passes only where nothing was drawn
void drawSky(const RzContext* ctx) {
    const SkyProgram& s = ctx->skyProgram;
    const Vec3 l = lightDirection();
    glUseProgram(s.program);
    glUniform3f(s.right, ctx->camRight.x, ctx->camRight.y, ctx->camRight.z);
    glUniform3f(s.up, ctx->camUp.x, ctx->camUp.y, ctx->camUp.z);
    glUniform3f(s.forward, ctx->camForward.x, ctx->camForward.y, ctx->camForward.z);
    glUniform3f(s.focal, ctx->focalX, ctx->focalY, 0.0f);
    glUniform3f(s.light, l.x, l.y, l.z);
    glUniform3f(s.color, ctx->backgroundR, ctx->backgroundG, ctx->backgroundB);
    glUniform1f(s.time, ctx->frameTime / 60.0f);
    // Day or night: the background colour's luminance (it only changes with the
    // atlas or rzSetBackgroundColor; cheap enough to work out each frame here)
    const float luma = 0.299f * ctx->backgroundR + 0.587f * ctx->backgroundG + 0.114f * ctx->backgroundB;
    glUniform1i(s.day, luma >= 0.45f ? 1 : 0);
    // The moon's axes: across the light's direction, one level, one up
    Vec3 side = cross(l, Vec3{ 0.0f, 1.0f, 0.0f });
    const float len = sqrtf(dot(side, side));
    side = { side.x / len, side.y / len, side.z / len };
    const Vec3 top = cross(side, l);
    glUniform3f(s.moonSide, side.x, side.y, side.z);
    glUniform3f(s.moonTop, top.x, top.y, top.z);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(ctx->skyVao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
}

} // namespace rz
