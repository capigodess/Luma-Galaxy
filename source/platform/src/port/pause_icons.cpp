// Pause menu icon buttons: the top-left gear (Options) and trophy
// (Achievements), drawn from the two repository icons as GX_TF_RGBA8 textures.
// See port/pause_icons.h.
#include "port/pause_icons.h"

#include <math.h>
#include <stdint.h>

#include <revolution/gx.h>
#include <revolution/mtx.h>

#include "port/pause_icons_data.h"

namespace {

struct Rect {
    float x0, y0, x1, y1;
};

// The stock PauseMenu ButtonAppear / ButtonEnd (anim_buttonappear.brlan /
// anim_buttonend.brlan): the button slides 300 layout units vertically with
// zero Hermite slopes at both ends (smoothstep), and fades linearly after a
// short hold. The PauseMenu layout is 456 units tall, the same as the screen
// height, so its vertical units map directly onto screen pixels by ratio.
const int kAppearFrames = 20;
const int kAppearFadeStart = 5;
const int kDisappearFadeFrames = 15;
const int kDisappearFrames = 20;
const float kSlideUnits = 300.0f;
const float kLayoutHeight = 456.0f;

enum IconAnim {
    kIconHidden,
    kIconAppearing,
    kIconReady,
    kIconDisappearing,
};

IconAnim sAnim = kIconHidden;
int sAnimFrame = 0;

float SmoothStep(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

float SlideOffsetY(float screenHeight) {
    const float distance = screenHeight * (kSlideUnits / kLayoutHeight);
    if (sAnim == kIconAppearing) {
        return distance * (1.0f - SmoothStep(static_cast<float>(sAnimFrame) / static_cast<float>(kAppearFrames)));
    }
    if (sAnim == kIconDisappearing) {
        return -distance * SmoothStep(static_cast<float>(sAnimFrame) / static_cast<float>(kDisappearFrames));
    }
    return 0.0f;
}

float Clamp01(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return t;
}

float AnimAlpha() {
    if (sAnim == kIconAppearing) {
        return Clamp01(static_cast<float>(sAnimFrame - kAppearFadeStart) / static_cast<float>(kAppearFrames - kAppearFadeStart));
    }
    if (sAnim == kIconDisappearing) {
        return 1.0f - Clamp01(static_cast<float>(sAnimFrame) / static_cast<float>(kDisappearFadeFrames));
    }
    return 1.0f;
}

// Both icons are the same circle in the top-left corner, sized from the
// screen height so they hold their proportions on 4:3 and 16:9.
Rect IconRect(float screenWidth, float screenHeight, int index, float offsetY = 0.0f) {
    Rect r{};
    const float d = screenHeight * 0.112f;
    const float margin = screenHeight * 0.026f;
    const float gap = screenHeight * 0.012f;
    r.x0 = margin + static_cast<float>(index) * (d + gap);
    r.y0 = margin + offsetY;
    r.x1 = r.x0 + d;
    r.y1 = r.y0 + d;
    if (r.x1 > screenWidth) {
        const float shift = r.x1 - screenWidth;
        r.x0 -= shift;
        r.x1 -= shift;
    }
    return r;
}

struct Col {
    unsigned char r, g, b, a;
};

struct SolidVtx {
    float x, y;
    unsigned char r, g, b, a;
};

const int kMaxSolidVerts = 1024;
SolidVtx sSolid[kMaxSolidVerts];
int sSolidCount = 0;

void AddSolidTri(SolidVtx a, SolidVtx b, SolidVtx c) {
    if (sSolidCount + 3 > kMaxSolidVerts) return;
    sSolid[sSolidCount++] = a;
    sSolid[sSolidCount++] = b;
    sSolid[sSolidCount++] = c;
}

void AddCircle(float cx, float cy, float r, Col c, int segs) {
    if (r <= 0.0f) return;
    SolidVtx center = {cx, cy, c.r, c.g, c.b, c.a};
    SolidVtx prev = {cx + r, cy, c.r, c.g, c.b, c.a};
    for (int i = 1; i <= segs; ++i) {
        const float a = 6.28318531f * static_cast<float>(i) / static_cast<float>(segs);
        SolidVtx cur = {cx + r * cosf(a), cy + r * sinf(a), c.r, c.g, c.b, c.a};
        AddSolidTri(center, prev, cur);
        prev = cur;
    }
}

void Projection(float width, float height) {
    Mtx44 projection;
    C_MTXOrtho(projection, 0.0f, height, 0.0f, width, -1000.0f, 1000.0f);
    GXSetProjection(projection, GX_ORTHOGRAPHIC);
    Mtx identity;
    PSMTXIdentity(identity);
    GXLoadPosMtxImm(identity, GX_PNMTX0);
    GXSetCurrentMtx(GX_PNMTX0);
}

void DrawSolid() {
    if (sSolidCount <= 0) return;
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XY, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_FALSE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
    GXSetChanCtrl(GX_COLOR1A1, GX_FALSE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
    GXSetNumTexGens(0);
    GXSetNumIndStages(0);
    GXSetNumTevStages(1);
    GXSetTevDirect(GX_TEVSTAGE0);
    GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    const GXColor black = {0, 0, 0, 0};
    GXSetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, black);
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_SET);
    GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GXSetCullMode(GX_CULL_NONE);
    GXBegin(GX_TRIANGLES, GX_VTXFMT0, static_cast<u16>(sSolidCount));
    for (int i = 0; i < sSolidCount; ++i) {
        const SolidVtx& v = sSolid[i];
        GXPosition2f32(v.x, v.y);
        GXColor4u8(v.r, v.g, v.b, v.a);
    }
    GXEnd();
}

bool sTexturesReady = false;
GXTexObj sOptionsTex;
GXTexObj sAchievementsTex;

void InitTextures() {
    if (sTexturesReady) return;
    sTexturesReady = true;
    GXInitTexObj(&sOptionsTex, const_cast<uint8_t*>(port_icons::kOptionsIcon), port_icons::kIconSize, port_icons::kIconSize,
                 GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GXInitTexObjLOD(&sOptionsTex, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GXInitTexObj(&sAchievementsTex, const_cast<uint8_t*>(port_icons::kAchievementsIcon), port_icons::kIconSize,
                 port_icons::kIconSize, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GXInitTexObjLOD(&sAchievementsTex, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
}

void SetTexturedState() {
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XY, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_FALSE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
    GXSetChanCtrl(GX_COLOR1A1, GX_FALSE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
    GXSetNumTexGens(1);
    GXSetTexCoordGen2(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY, GX_FALSE, GX_PTIDENTITY);
    GXSetNumIndStages(0);
    GXSetNumTevStages(1);
    GXSetTevDirect(GX_TEVSTAGE0);
    GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_MODULATE);
    const GXColor black = {0, 0, 0, 0};
    GXSetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, black);
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_SET);
    GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GXSetCullMode(GX_CULL_NONE);
}

void DrawIcon(const GXTexObj* tex, const Rect& r, unsigned char alpha) {
    GXLoadTexObj(tex, GX_TEXMAP0);
    GXBegin(GX_TRIANGLES, GX_VTXFMT0, 6);
    GXPosition2f32(r.x0, r.y0);
    GXColor4u8(255, 255, 255, alpha);
    GXTexCoord2f32(0.0f, 0.0f);
    GXPosition2f32(r.x1, r.y0);
    GXColor4u8(255, 255, 255, alpha);
    GXTexCoord2f32(1.0f, 0.0f);
    GXPosition2f32(r.x0, r.y1);
    GXColor4u8(255, 255, 255, alpha);
    GXTexCoord2f32(0.0f, 1.0f);
    GXPosition2f32(r.x1, r.y0);
    GXColor4u8(255, 255, 255, alpha);
    GXTexCoord2f32(1.0f, 0.0f);
    GXPosition2f32(r.x1, r.y1);
    GXColor4u8(255, 255, 255, alpha);
    GXTexCoord2f32(1.0f, 1.0f);
    GXPosition2f32(r.x0, r.y1);
    GXColor4u8(255, 255, 255, alpha);
    GXTexCoord2f32(0.0f, 1.0f);
    GXEnd();
}

int IconAt(float x, float y, float screenWidth, float screenHeight, float offsetY) {
    for (int i = 0; i < 2; ++i) {
        const Rect r = IconRect(screenWidth, screenHeight, i, offsetY);
        const float cx = (r.x0 + r.x1) * 0.5f;
        const float cy = (r.y0 + r.y1) * 0.5f;
        const float radius = (r.x1 - r.x0) * 0.55f;
        const float dx = x - cx, dy = y - cy;
        if (dx * dx + dy * dy <= radius * radius) return i + 1;
    }
    return 0;
}

}  // namespace

extern "C" int port_pause_icons_hit(float normX, float normY, float screenWidth, float screenHeight) {
    if (screenWidth <= 0.0f || screenHeight <= 0.0f) return 0;
    // Like the native ButtonPaneControllers they only accept pointing once
    // ButtonAppear has finished and they have reached their Wait state.
    if (sAnim != kIconReady) return 0;
    const float x = (normX * 0.5f + 0.5f) * screenWidth;
    const float y = (normY * 0.5f + 0.5f) * screenHeight;
    return IconAt(x, y, screenWidth, screenHeight, SlideOffsetY(screenHeight));
}

extern "C" void port_pause_icons_play_appear(void) {
    sAnim = kIconAppearing;
    sAnimFrame = 0;
}

extern "C" void port_pause_icons_play_disappear(void) {
    sAnim = kIconDisappearing;
    sAnimFrame = 0;
}

extern "C" void port_pause_icons_update(void) {
    if (sAnim == kIconAppearing) {
        if (sAnimFrame < kAppearFrames) ++sAnimFrame;
        if (sAnimFrame >= kAppearFrames) {
            sAnim = kIconReady;
            sAnimFrame = 0;
        }
    } else if (sAnim == kIconDisappearing) {
        if (sAnimFrame < kDisappearFrames) ++sAnimFrame;
        if (sAnimFrame >= kDisappearFrames) {
            sAnim = kIconHidden;
            sAnimFrame = 0;
        }
    }
}

extern "C" void port_pause_icons_reset(void) {
    sAnim = kIconHidden;
    sAnimFrame = 0;
}

extern "C" void port_pause_icons_draw(float screenWidth, float screenHeight, int hover, float alpha) {
    if (sAnim == kIconHidden) return;
    alpha *= AnimAlpha();
    if (screenWidth <= 0.0f || screenHeight <= 0.0f || alpha <= 0.001f) return;
    if (alpha > 1.0f) alpha = 1.0f;

    InitTextures();
    Projection(screenWidth, screenHeight);

    const float offsetY = SlideOffsetY(screenHeight);

    // A dark, slightly larger disc behind each icon keeps the round art crisp
    // against the bright parts of the pause backdrop; the hovered one gets a
    // gold rim.
    sSolidCount = 0;
    for (int i = 0; i < 2; ++i) {
        const Rect r = IconRect(screenWidth, screenHeight, i, offsetY);
        const float cx = (r.x0 + r.x1) * 0.5f;
        const float cy = (r.y0 + r.y1) * 0.5f;
        const float rad = (r.x1 - r.x0) * 0.5f;
        const bool hot = hover == i + 1;
        const unsigned char baseA = static_cast<unsigned char>(alpha * (hot ? 210.0f : 130.0f) + 0.5f);
        const Col rim = {hot ? 255 : 160, hot ? 205 : 185, hot ? 92 : 205, baseA};
        const Col body = {10, 16, 32, static_cast<unsigned char>(alpha * 200.0f + 0.5f)};
        AddCircle(cx, cy, rad * 1.10f, rim, 28);
        AddCircle(cx, cy, rad * 1.04f, body, 28);
    }
    DrawSolid();

    sSolidCount = 0;
    SetTexturedState();
    const unsigned char iconAlpha = static_cast<unsigned char>(alpha * 255.0f + 0.5f);
    DrawIcon(&sOptionsTex, IconRect(screenWidth, screenHeight, 0, offsetY), iconAlpha);
    DrawIcon(&sAchievementsTex, IconRect(screenWidth, screenHeight, 1, offsetY), iconAlpha);

    GXSetZMode(GX_FALSE, GX_NEVER, GX_FALSE);
    GXSetCullMode(GX_CULL_NONE);
}
