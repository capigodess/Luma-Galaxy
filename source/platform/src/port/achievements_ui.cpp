// Achievements panel and toast for the PC/Android port (SMG_001 .. SMG_050).
//
// The panel opens from the second extra button of the pause menu ("Logros",
// PauseMenu.cpp) and is drawn in plain GX triangles plus nw4r::ut::CharWriter,
// in the same game font and colours as options_menu.cpp. The unlock toast is
// drawn from GameScene::draw2D every frame.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <revolution/gx.h>
#include <revolution/mtx.h>

#include "Game/Screen/LayoutActor.hpp"
#include "Game/Util/GamePadUtil.hpp"
#include "Game/Util/LayoutUtil.hpp"
#include "Game/Util/SceneUtil.hpp"
#include "Game/Util/ScreenUtil.hpp"
#include "Game/Util/SoundUtil.hpp"
#include "Game/Util/SystemUtil.hpp"
#include "nw4r/ut/CharWriter.h"
#include "nw4r/ut/Font.h"

#include "port/achievements.h"
#include "port/port.h"

extern "C" int win_pointer_pressed(void);
extern "C" int64_t port_host_time_ns(void);

namespace {

// ---------------------------------------------------------------- the state
bool sOpen = false;
float sFade = 0.0f;
int sSel = 0;

struct Col {
    unsigned char r, g, b, a;
};
struct Vtx {
    float x, y;
    unsigned char r, g, b, a;
};

const int kMaxVerts = 4096;
Vtx sVerts[kMaxVerts];
int sVertCount = 0;

const Col kWhite = {255, 255, 255, 255};
const Col kSoft = {235, 242, 248, 255};
const Col kGold = {255, 205, 92, 255};
const Col kPill = {16, 26, 48, 200};
const Col kPillHot = {44, 72, 118, 238};
const Col kRim = {120, 140, 175, 120};
const Col kLocked = {70, 86, 116, 255};

Col Faded(Col c, float mul) {
    float a = static_cast<float>(c.a) * sFade * mul + 0.5f;
    if (a < 0.0f) a = 0.0f;
    if (a > 255.0f) a = 255.0f;
    c.a = static_cast<unsigned char>(a);
    return c;
}

int Utf8ToWide(const char* text, char16_t* out, int max) {
    int n = 0;
    for (int i = 0; text[i] && n < max - 2; i++) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        unsigned int cp = c;
        int extra = 0;
        if (c >= 0xF0) {
            cp = c & 0x07u;
            extra = 3;
        } else if (c >= 0xE0) {
            cp = c & 0x0Fu;
            extra = 2;
        } else if (c >= 0xC0) {
            cp = c & 0x1Fu;
            extra = 1;
        } else if (c >= 0x80) {
            cp = 0xFFFDu;
        }
        for (int k = 0; k < extra && (static_cast<unsigned char>(text[i + 1]) & 0xC0u) == 0x80u; k++) {
            cp = (cp << 6) | (static_cast<unsigned char>(text[++i]) & 0x3Fu);
        }
        if (cp >= 0x10000u) {
            cp -= 0x10000u;
            out[n++] = static_cast<char16_t>(0xD800u + (cp >> 10));
            if (n < max - 1) out[n++] = static_cast<char16_t>(0xDC00u + (cp & 0x3FFu));
        } else {
            out[n++] = static_cast<char16_t>(cp);
        }
    }
    out[n] = 0;
    return n;
}

// ---------------------------------------------------------------- the paint
void ResetVerts() {
    sVertCount = 0;
}

void AddTri(Vtx a, Vtx b, Vtx c) {
    if (sVertCount + 3 > kMaxVerts) return;
    sVerts[sVertCount++] = a;
    sVerts[sVertCount++] = b;
    sVerts[sVertCount++] = c;
}

void AddQuad(float x0, float y0, float x1, float y1, Col c) {
    Vtx a = {x0, y0, c.r, c.g, c.b, c.a};
    Vtx b = {x1, y0, c.r, c.g, c.b, c.a};
    Vtx d = {x1, y1, c.r, c.g, c.b, c.a};
    Vtx e = {x0, y1, c.r, c.g, c.b, c.a};
    AddTri(a, b, d);
    AddTri(a, d, e);
}

void AddCircle(float cx, float cy, float r, Col c, int segs) {
    if (r <= 0.0f) return;
    Vtx center = {cx, cy, c.r, c.g, c.b, c.a};
    Vtx prev = {cx + r, cy, c.r, c.g, c.b, c.a};
    for (int i = 1; i <= segs; i++) {
        const float a = 6.28318531f * static_cast<float>(i) / static_cast<float>(segs);
        Vtx cur = {cx + r * cosf(a), cy + r * sinf(a), c.r, c.g, c.b, c.a};
        AddTri(center, prev, cur);
        prev = cur;
    }
}

void AddCornerFan(float cx, float cy, float r, float a0, float a1, Col c, int segs) {
    Vtx center = {cx, cy, c.r, c.g, c.b, c.a};
    Vtx prev = {cx + r * cosf(a0), cy + r * sinf(a0), c.r, c.g, c.b, c.a};
    for (int i = 1; i <= segs; i++) {
        const float a = a0 + (a1 - a0) * static_cast<float>(i) / static_cast<float>(segs);
        Vtx cur = {cx + r * cosf(a), cy + r * sinf(a), c.r, c.g, c.b, c.a};
        AddTri(center, prev, cur);
        prev = cur;
    }
}

void AddRoundRect(float x0, float y0, float x1, float y1, float r, Col c) {
    if (x1 - x0 < 1.0f || y1 - y0 < 1.0f) return;
    if (r > (x1 - x0) * 0.5f) r = (x1 - x0) * 0.5f;
    if (r > (y1 - y0) * 0.5f) r = (y1 - y0) * 0.5f;
    if (r < 0.5f) {
        AddQuad(x0, y0, x1, y1, c);
        return;
    }
    AddQuad(x0, y0 + r, x1, y1 - r, c);
    AddQuad(x0 + r, y0, x1 - r, y1, c);
    const int segs = 8;
    AddCornerFan(x0 + r, y0 + r, r, 3.14159265f, 4.71238898f, c, segs);
    AddCornerFan(x1 - r, y0 + r, r, 4.71238898f, 6.28318531f, c, segs);
    AddCornerFan(x1 - r, y1 - r, r, 0.0f, 1.57079633f, c, segs);
    AddCornerFan(x0 + r, y1 - r, r, 1.57079633f, 3.14159265f, c, segs);
}

void AddPill(float x0, float y0, float x1, float y1, float r, Col fill, Col rim) {
    AddRoundRect(x0 - 2.0f, y0 - 2.0f, x1 + 2.0f, y1 + 2.0f, r + 2.0f, rim);
    AddRoundRect(x0, y0, x1, y1, r, fill);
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

void DrawShapes() {
    if (sVertCount <= 0) return;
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
    for (int start = 0; start < sVertCount; start += 3000) {
        const int n = sVertCount - start < 3000 ? sVertCount - start : 3000;
        GXBegin(GX_TRIANGLES, GX_VTXFMT0, static_cast<u16>(n));
        for (int i = start; i < start + n; i++) {
            const Vtx& v = sVerts[i];
            GXPosition2f32(v.x, v.y);
            GXColor4u8(v.r, v.g, v.b, v.a);
        }
        GXEnd();
    }
}

float TextWidth(const nw4r::ut::Font* font, const char16_t* s, float size) {
    float w = 0.0f;
    for (; *s; ++s) w += static_cast<float>(font->GetCharWidth(static_cast<u16>(*s)));
    const float h = static_cast<float>(font->GetHeight());
    return h > 0.0f ? w * size / h : 0.0f;
}

void DrawText(nw4r::ut::CharWriter& writer, const nw4r::ut::Font* font, const char* text, float x, float y, float size, int align, Col color) {
    if (text == nullptr) return;
    char16_t buf[256];
    const int n = Utf8ToWide(text, buf, static_cast<int>(sizeof(buf) / sizeof(buf[0])));
    const float h = static_cast<float>(font->GetHeight());
    const float scale = h > 0.0f ? size / h : 0.0f;
    if (align != 0) {
        const float w = TextWidth(font, buf, size);
        x -= align == 1 ? w * 0.5f : w;
    }
    writer.SetScale(scale, scale);
    writer.SetTextColor(nw4r::ut::Color((u32(color.r) << 24) | (u32(color.g) << 16) | (u32(color.b) << 8) | color.a));
    float cx = x;
    for (int i = 0; i < n; ++i) {
        writer.SetCursor(cx, y, 0.0f);
        cx += writer.Print(static_cast<u16>(buf[i]));
    }
}

void DrawShadowedText(nw4r::ut::CharWriter& writer, const nw4r::ut::Font* font, const char* text, float x, float y, float size, int align, Col color) {
    const Col shadow = {0, 0, 0, color.a};
    float dx = size * 0.055f;
    if (dx < 0.80f) dx = 0.80f;
    if (dx > 2.10f) dx = 2.10f;
    const float dy = dx * 1.12f;
    DrawText(writer, font, text, x + dx, y + dy, size, align, shadow);
    DrawText(writer, font, text, x, y, size, align, color);
}

struct Layout {
    float w, h;
    float x0, x1;
    float titleY, titleSize;
    float progY, progSize;
    float listTop, rowH, gap, rowPad;
    int rows;
    float lineY;
    float hintY, hintSize;
    float backX0, backY0, backX1, backY1, backSize;
};

Layout MakeLayout() {
    Layout l{};
    l.w = static_cast<float>(MR::getScreenWidth());
    l.h = static_cast<float>(MR::getScreenHeight());
    l.x0 = l.w * 0.055f;
    l.x1 = l.w * 0.945f;
    l.titleY = l.h * 0.045f;
    l.titleSize = l.h * 0.060f;
    l.progY = l.h * 0.118f;
    l.progSize = l.h * 0.028f;
    l.lineY = l.h * 0.165f;
    l.listTop = l.h * 0.190f;
    l.rows = 7;
    l.gap = l.h * 0.011f;
    l.rowH = (l.h * 0.735f - l.gap * (l.rows - 1)) / static_cast<float>(l.rows);
    l.rowPad = l.rowH * 0.36f;
    l.hintY = l.h * 0.945f;
    l.hintSize = l.h * 0.022f;
    l.backX0 = l.x0;
    l.backY0 = l.h * 0.930f;
    l.backX1 = l.x0 + l.w * 0.098f;
    l.backY1 = l.h * 0.978f;
    l.backSize = l.h * 0.026f;
    return l;
}

const char* DisplayName(const PortAchInfo& info) {
    if (info.hidden && !info.unlocked) {
        return "???";
    }
    return info.name;
}

const char* DisplayDesc(const PortAchInfo& info, char* buf, size_t n) {
    if (info.hidden && !info.unlocked) {
        return "Logro secreto: desbloquéalo para descubrirlo.";
    }
    if (info.unlocked && info.unlockedAt != nullptr && info.unlockedAt[0] != '\0') {
        char date[11] = "";
        for (int i = 0; i < 10 && info.unlockedAt[i] != '\0'; ++i) {
            date[i] = info.unlockedAt[i];
        }
        date[10] = '\0';
        snprintf(buf, n, "%s  (%s)", info.desc, date);
        return buf;
    }
    return info.desc;
}

void ClosePanel() {
    if (!sOpen) return;
    sOpen = false;
    sFade = 0.0f;
    MR::startSystemSE("SE_SY_TALK_OK", -1, -1);
    port_log("[ach] panel closed");
}

// ---------------------------------------------------------------- the toast
struct ToastItem {
    int idx;
    int64_t startNs;
};
ToastItem sToasts[4];
int sToastCount = 0;

}  // namespace

// ---------------------------------------------------------------- the game's entry points
extern "C" {

void port_ach_ui_open(void) {
    sOpen = true;
    sFade = 0.0f;
    sSel = 0;
    win_pointer_pressed();  // drop a click/tap that happened before the panel opened
    MR::startSystemSE("SE_SY_TALK_OK", -1, -1);
    port_log("[ach] panel open");
}

int port_ach_turnSelecting(void) {
    if (!sOpen) {
        return 0;
    }
    if (sFade < 1.0f) {
        sFade += 0.10f;
        if (sFade > 1.0f) sFade = 1.0f;
    }

    if (MR::testCorePadTriggerUp(0)) {
        if (sSel > 0) {
            --sSel;
            MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
        }
    }
    if (MR::testCorePadTriggerDown(0)) {
        if (sSel < PORT_ACH_COUNT - 1) {
            ++sSel;
            MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
        }
    }

    if (MR::testCorePadTriggerB(0) || win_pointer_pressed() != 0) {
        ClosePanel();
    }
    return 1;
}

void port_ach_control(int selecting) {
    if (!selecting && sOpen) {
        sOpen = false;
        sFade = 0.0f;
    }
}

int port_ach_is_open(void) {
    return sOpen ? 1 : 0;
}

void port_ach_draw(void) {
    if (!sOpen) {
        return;
    }
    const nw4r::ut::Font* font = MR::getFontOnCurrentLanguage();
    if (!font) {
        return;
    }

    const Layout l = MakeLayout();
    const int unlocked = port_ach_unlocked_count();
    int totalPoints = 0;
    int unlockedPoints = 0;
    for (int i = 0; i < PORT_ACH_COUNT; ++i) {
        PortAchInfo info;
        port_ach_get_info(i, &info);
        totalPoints += info.points;
        if (info.unlocked) {
            unlockedPoints += info.points;
        }
    }

    const int rows = l.rows < PORT_ACH_COUNT ? l.rows : PORT_ACH_COUNT;
    int first = sSel - rows / 2;
    if (first < 0) first = 0;
    if (first > PORT_ACH_COUNT - rows) first = PORT_ACH_COUNT - rows;

    ResetVerts();

    // Full-screen backdrop, title rules and the list rows.
    AddQuad(0.0f, 0.0f, l.w, l.h, Faded(Col{8, 12, 24, 238}, 1.0f));
    AddQuad(l.x0, l.lineY, l.x1, l.lineY + 1.5f, Faded(kRim, 1.0f));

    for (int r = 0; r < rows; ++r) {
        const int idx = first + r;
        const float y0 = l.listTop + static_cast<float>(r) * (l.rowH + l.gap);
        const float y1 = y0 + l.rowH;
        const bool selected = idx == sSel;

        PortAchInfo info;
        port_ach_get_info(idx, &info);

        const Col rim = selected ? Faded(kGold, 1.0f) : Faded(kRim, 1.0f);
        const Col fill = selected ? Faded(kPillHot, 1.0f) : Faded(kPill, 1.0f);
        const float radius = l.rowH * 0.24f;
        AddPill(l.x0, y0, l.x1, y1, radius, fill, rim);

        const float dotX = l.x0 + l.rowH * 0.42f;
        const float dotY = (y0 + y1) * 0.5f;
        if (info.unlocked) {
            AddCircle(dotX, dotY, l.rowH * 0.17f, Faded(kGold, 1.0f), 20);
        } else {
            AddCircle(dotX, dotY, l.rowH * 0.17f, Faded(kLocked, 1.0f), 20);
            AddCircle(dotX, dotY, l.rowH * 0.10f, Faded(Col{16, 26, 48, 255}, 1.0f), 20);
        }
    }

    // "Volver" pill (bottom left).
    AddPill(l.backX0, l.backY0, l.backX1, l.backY1, 12.0f, Faded(Col{24, 37, 66, 242}, 1.0f), Faded(kGold, 1.0f));

    Projection(l.w, l.h);
    DrawShapes();

    nw4r::ut::CharWriter writer;
    writer.SetFont(*font);
    writer.SetupGX();
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);

    DrawShadowedText(writer, font, "LOGROS", l.w * 0.5f, l.titleY, l.titleSize, 1, Faded(kWhite, 1.0f));

    char progress[96];
    snprintf(progress, sizeof progress, "%d / %d logros   -   %d / %d puntos", unlocked, PORT_ACH_COUNT, unlockedPoints, totalPoints);
    DrawShadowedText(writer, font, progress, l.w * 0.5f, l.progY, l.progSize, 1, Faded(kGold, 1.0f));

    for (int r = 0; r < rows; ++r) {
        const int idx = first + r;
        const float y0 = l.listTop + static_cast<float>(r) * (l.rowH + l.gap);
        const bool selected = idx == sSel;

        PortAchInfo info;
        port_ach_get_info(idx, &info);

        const float textX = l.x0 + l.rowH * 0.80f;
        const float nameY = y0 + l.rowH * 0.11f;
        const float nameSize = l.rowH * 0.33f;
        const float descY = y0 + l.rowH * 0.55f;
        const float descSize = l.rowH * 0.215f;

        const Col nameCol = info.unlocked ? Faded(kWhite, 1.0f) : Faded(Col{205, 215, 232, 255}, 1.0f);
        const Col descCol = Faded(kSoft, 0.92f);
        DrawShadowedText(writer, font, DisplayName(info), textX, nameY, nameSize, 0, nameCol);

        char descBuf[256];
        DrawShadowedText(writer, font, DisplayDesc(info, descBuf, sizeof descBuf), textX, descY, descSize, 0, descCol);

        char pts[32];
        if (info.hidden && !info.unlocked) {
            snprintf(pts, sizeof pts, "???");
        } else {
            snprintf(pts, sizeof pts, "%d pts", info.points);
        }
        DrawShadowedText(writer, font, pts, l.x1 - l.rowH * 0.32f, nameY + l.rowH * 0.03f, l.rowH * 0.24f, 2,
                         info.unlocked ? Faded(kGold, 1.0f) : Faded(Col{150, 165, 190, 255}, 1.0f));

        if (selected) {
            (void)selected;
        }
    }

    DrawShadowedText(writer, font, "Volver", (l.backX0 + l.backX1) * 0.5f, (l.backY0 + l.backY1) * 0.5f - l.backSize * 0.55f,
                     l.backSize, 1, Faded(kWhite, 1.0f));
    DrawShadowedText(writer, font, "Arriba / Abajo: elegir    B o clic: volver", l.w * 0.5f, l.hintY, l.hintSize, 1,
                     Faded(kSoft, 0.80f));

    GXSetZMode(GX_FALSE, GX_NEVER, GX_FALSE);
    GXSetCullMode(GX_CULL_NONE);
}

void port_ach_draw_toast(void) {
    int idx;
    while ((idx = port_ach_pop_toast()) >= 0) {
        if (sToastCount >= 4) {
            memmove(&sToasts[0], &sToasts[1], sizeof(ToastItem) * 3);
            sToastCount = 3;
        }
        sToasts[sToastCount].idx = idx;
        sToasts[sToastCount].startNs = port_host_time_ns();
        ++sToastCount;
    }
    if (sToastCount <= 0) {
        return;
    }

    const int64_t now = port_host_time_ns();
    const int64_t duration = 4000000000LL;
    int kept = 0;
    for (int i = 0; i < sToastCount; ++i) {
        if (now - sToasts[i].startNs < duration) {
            if (kept != i) {
                sToasts[kept] = sToasts[i];
            }
            ++kept;
        }
    }
    sToastCount = kept;
    if (sToastCount <= 0) {
        return;
    }

    const nw4r::ut::Font* font = MR::getFontOnCurrentLanguage();
    if (!font) {
        return;
    }

    const float w = static_cast<float>(MR::getScreenWidth());
    const float h = static_cast<float>(MR::getScreenHeight());
    const float tw = w * 0.43f;
    const float th = h * 0.105f;
    const float gap = h * 0.016f;
    const float x1 = w * 0.965f;
    const float x0 = x1 - tw;

    struct DrawItem {
        float x0, y0, x1, y1, th, alpha;
        int idx;
    };
    DrawItem items[4];
    int count = 0;

    ResetVerts();
    for (int i = 0; i < sToastCount && count < 4; ++i) {
        const double age = static_cast<double>(now - sToasts[i].startNs) / 1000000000.0;
        float af = 1.0f;
        if (age < 0.22) af = static_cast<float>(age / 0.22);
        if (age > 3.5) af = static_cast<float>((4.0 - age) / 0.5);
        if (af < 0.0f) af = 0.0f;
        if (af > 1.0f) af = 1.0f;

        const float y0 = h * 0.030f + static_cast<float>(i) * (th + gap);
        const float y1 = y0 + th;
        DrawItem& it = items[count++];
        it.x0 = x0;
        it.y0 = y0;
        it.x1 = x1;
        it.y1 = y1;
        it.th = th;
        it.alpha = af;
        it.idx = sToasts[i].idx;

        Col fill = {16, 26, 48, static_cast<unsigned char>(236.0f * af + 0.5f)};
        Col rim = {255, 205, 92, static_cast<unsigned char>(255.0f * af + 0.5f)};
        Col dot = {255, 205, 92, static_cast<unsigned char>(255.0f * af + 0.5f)};
        AddPill(x0, y0, x1, y1, th * 0.28f, fill, rim);
        AddCircle(x0 + th * 0.52f, (y0 + y1) * 0.5f, th * 0.22f, dot, 20);
        AddCircle(x0 + th * 0.52f, (y0 + y1) * 0.5f, th * 0.11f, fill, 20);
    }
    if (count <= 0) {
        return;
    }

    Projection(w, h);
    DrawShapes();

    nw4r::ut::CharWriter writer;
    writer.SetFont(*font);
    writer.SetupGX();
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);

    for (int i = 0; i < count; ++i) {
        const DrawItem& it = items[i];
        PortAchInfo info;
        port_ach_get_info(it.idx, &info);
        const unsigned char a = static_cast<unsigned char>(it.alpha * 255.0f + 0.5f);
        const float tx = it.x0 + it.th * 0.98f;

        static const char kHeader[] = "LOGRO DESBLOQUEADO";
        DrawShadowedText(writer, font, kHeader, tx, it.y0 + it.th * 0.13f, h * 0.019f, 0, Col{235, 242, 248, a});
        DrawShadowedText(writer, font, info.name, tx, it.y0 + it.th * 0.40f, h * 0.031f, 0, Col{255, 255, 255, a});

        char pts[32];
        snprintf(pts, sizeof pts, "+%d pts", info.points);
        DrawShadowedText(writer, font, pts, it.x1 - it.th * 0.22f, it.y0 + it.th * 0.47f, h * 0.026f, 2,
                         Col{255, 205, 92, a});
    }

    GXSetZMode(GX_FALSE, GX_NEVER, GX_FALSE);
    GXSetCullMode(GX_CULL_NONE);
}

}  // extern "C"
