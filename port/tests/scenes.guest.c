// Small pictures, drawn through the game's graphics library. port/tests/scenes.test.mjs shows
// them in a browser and compares some pixels with what the console would show. The expected
// values come from the documented formulas, not from the port.
#include "check.h"

#include "Dolphin/gx.h"
#include "Dolphin/mtx.h"
#include "Dolphin/os.h"
#include "math.h"

#ifndef GXSetTexCoordGen
#define GXSetTexCoordGen(coord, type, source, matrix)                                                                  \
    GXSetTexCoordGen2(coord, type, source, matrix, GX_FALSE, GX_PTIDENTITY)
#endif

#define SCREEN_WIDTH 640
#define SCREEN_HEIGHT 448

extern void port_gx_present(void);
extern void gpu_skip_frame(u32 skip);

static u8 frameBuffer[32]; // never written, the picture goes to the page

// ---- Expectations ----

static void expect(s32 x, s32 y, u32 rgb, s32 tolerance) {
    char text[64];
    sprintf(text, "expect %d %d %06x %d", x, y, rgb, tolerance);
    port_print(text);
}

static u32 mix_channel(u32 a, u32 b, u32 shift, f32 t) {
    f32 from = a >> shift & 0xFF, to = b >> shift & 0xFF;
    return (u32)(from + (to - from) * t + 0.5f) << shift;
}

static u32 mix_colors(u32 a, u32 b, f32 t) {
    return mix_channel(a, b, 16, t) | mix_channel(a, b, 8, t) | mix_channel(a, b, 0, t);
}

static GXColor gx_color(u32 rgba) {
    GXColor color;
    color.r = rgba >> 24;
    color.g = rgba >> 16;
    color.b = rgba >> 8;
    color.a = rgba;
    return color;
}

// ---- Set-up ----

static void vertex_format(BOOL normal, BOOL color, BOOL texture) {
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    if (normal) {
        GXSetVtxDesc(GX_VA_NRM, GX_DIRECT);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    }
    if (color) {
        GXSetVtxDesc(GX_VA_CLR0, GX_DIRECT);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    }
    if (texture) {
        GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    }
}

static void use_colors(void) {
    GXSetNumTexGens(0);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    vertex_format(FALSE, TRUE, FALSE);
}

static void begin(u32 background) {
    Mtx44 projection;
    Mtx identity;

    GXSetCopyClear(gx_color(background), 0xFFFFFF);
    GXSetDispCopySrc(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
    GXSetColorUpdate(GX_TRUE);
    GXSetAlphaUpdate(GX_TRUE);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GXCopyDisp(frameBuffer, GX_TRUE);

    GXSetViewport(0.0f, 0.0f, SCREEN_WIDTH, SCREEN_HEIGHT, 0.0f, 1.0f);
    GXSetScissor(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
    C_MTXOrtho(projection, 0.0f, SCREEN_HEIGHT, 0.0f, SCREEN_WIDTH, 0.0f, 100.0f);
    GXSetProjection(projection, GX_ORTHOGRAPHIC);
    PSMTXIdentity(identity);
    GXLoadPosMtxImm(identity, GX_PNMTX0);
    GXLoadNrmMtxImm(identity, GX_PNMTX0);
    GXSetCurrentMtx(GX_PNMTX0);
    GXSetCullMode(GX_CULL_NONE);
    GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GXSetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, gx_color(0));
    GXSetNumIndStages(0);
    GXSetNumTevStages(1);
    GXSetTevDirect(GX_TEVSTAGE0);
    GXSetTevDirect(GX_TEVSTAGE1);
    GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_FALSE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
    use_colors();
}

static void end(void) {
    GXDrawDone();
    GXCopyDisp(frameBuffer, GX_FALSE);
    GXFlush();
    port_gx_present();
}

static void corner(f32 x, f32 y, f32 z, u32 color, f32 s, f32 t, BOOL textured) {
    GXPosition3f32(x, y, z);
    GXColor1u32(color);
    if (textured) {
        GXTexCoord2f32(s, t);
    }
}

// Clockwise on the screen, which is the front for the console.
static void quad_at(f32 x, f32 y, f32 z, f32 w, f32 h, u32 color, BOOL textured) {
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    corner(x, y, z, color, 0.0f, 0.0f, textured);
    corner(x + w, y, z, color, 1.0f, 0.0f, textured);
    corner(x + w, y + h, z, color, 1.0f, 1.0f, textured);
    corner(x, y + h, z, color, 0.0f, 1.0f, textured);
    GXEnd();
}

static void quad(f32 x, f32 y, f32 w, f32 h, u32 color) {
    quad_at(x, y, -1.0f, w, h, color, FALSE);
}

static void textured_quad(f32 x, f32 y, f32 w, f32 h, u32 color) {
    quad_at(x, y, -1.0f, w, h, color, TRUE);
}

static void use_texture(GXTexObj* texture, GXTevMode mode) {
    vertex_format(FALSE, TRUE, TRUE);
    GXSetNumTexGens(1);
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2X4, GX_TG_TEX0, GX_IDENTITY);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, mode);
    GXLoadTexObj(texture, GX_TEXMAP0);
}

// ---- Scenes: triangles ----

void scene_corners(void) {
    begin(0x204060FF);
    quad(0.0f, 0.0f, 100.0f, 100.0f, 0xFF0000FF);
    quad(540.0f, 0.0f, 100.0f, 100.0f, 0x00FF00FF);
    quad(0.0f, 348.0f, 100.0f, 100.0f, 0x0000FFFF);
    quad(540.0f, 348.0f, 100.0f, 100.0f, 0xFFFFFFFF);
    // Colors run evenly from corner to corner.
    GXBegin(GX_TRIANGLES, GX_VTXFMT0, 3);
    corner(220.0f, 100.0f, -1.0f, 0x000000FF, 0.0f, 0.0f, FALSE);
    corner(420.0f, 100.0f, -1.0f, 0xC80000FF, 0.0f, 0.0f, FALSE);
    corner(220.0f, 300.0f, -1.0f, 0x00C800FF, 0.0f, 0.0f, FALSE);
    GXEnd();
    end();
    expect(1, 1, 0xFF0000, 0);
    expect(98, 98, 0xFF0000, 0);
    expect(101, 50, 0x204060, 0);
    expect(638, 1, 0x00FF00, 0);
    expect(1, 446, 0x0000FF, 0);
    expect(638, 446, 0xFFFFFF, 0);
    expect(270, 150, 0x323200, 2);
    expect(320, 120, 0x641400, 2);
    expect(400, 280, 0x204060, 0);
}

void scene_culling(void) {
    u32 i;
    begin(0x000000FF);
    for (i = 0; i < 4; i++) {
        BOOL clockwise = i & 1;
        f32 x = 100.0f * (f32)i, z = -1.0f;
        GXSetCullMode(i < 2 ? GX_CULL_BACK : GX_CULL_FRONT);
        GXBegin(GX_TRIANGLESTRIP, GX_VTXFMT0, 4);
        corner(x + (clockwise ? 0.0f : 80.0f), 20.0f, z, 0xFFFF00FF, 0.0f, 0.0f, FALSE);
        corner(x + (clockwise ? 80.0f : 0.0f), 20.0f, z, 0xFFFF00FF, 0.0f, 0.0f, FALSE);
        corner(x + (clockwise ? 0.0f : 80.0f), 90.0f, z, 0xFFFF00FF, 0.0f, 0.0f, FALSE);
        corner(x + (clockwise ? 80.0f : 0.0f), 90.0f, z, 0xFFFF00FF, 0.0f, 0.0f, FALSE);
        GXEnd();
    }
    // A fan and a quad with the front to the viewer.
    GXSetCullMode(GX_CULL_BACK);
    GXBegin(GX_TRIANGLEFAN, GX_VTXFMT0, 5);
    corner(50.0f, 150.0f, -1.0f, 0x00FFFFFF, 0.0f, 0.0f, FALSE);
    corner(90.0f, 180.0f, -1.0f, 0x00FFFFFF, 0.0f, 0.0f, FALSE);
    corner(70.0f, 220.0f, -1.0f, 0x00FFFFFF, 0.0f, 0.0f, FALSE);
    corner(30.0f, 220.0f, -1.0f, 0x00FFFFFF, 0.0f, 0.0f, FALSE);
    corner(10.0f, 180.0f, -1.0f, 0x00FFFFFF, 0.0f, 0.0f, FALSE);
    GXEnd();
    quad(120.0f, 150.0f, 60.0f, 60.0f, 0xFF00FFFF);
    end();
    expect(40, 40, 0x000000, 0);
    expect(140, 40, 0xFFFF00, 0);
    expect(110, 80, 0xFFFF00, 0);
    expect(170, 30, 0xFFFF00, 0);
    expect(240, 40, 0xFFFF00, 0);
    expect(340, 40, 0x000000, 0);
    expect(50, 200, 0x00FFFF, 0);
    expect(80, 185, 0x00FFFF, 0);
    expect(20, 185, 0x00FFFF, 0);
    expect(150, 180, 0xFF00FF, 0);
}

void scene_depth(void) {
    begin(0x000000FF);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    quad_at(10.0f, 10.0f, -20.0f, 100.0f, 100.0f, 0xFF0000FF, FALSE);
    quad_at(60.0f, 60.0f, -50.0f, 100.0f, 100.0f, 0x00FF00FF, FALSE); // behind
    quad_at(60.0f, 10.0f, -10.0f, 100.0f, 30.0f, 0x0000FFFF, FALSE);  // in front
    GXSetZMode(GX_TRUE, GX_GREATER, GX_FALSE);
    quad_at(10.0f, 90.0f, -30.0f, 60.0f, 60.0f, 0xFFFFFFFF, FALSE); // only over what is closer
    GXSetZMode(GX_FALSE, GX_NEVER, GX_TRUE);                       // no test at all
    quad_at(200.0f, 10.0f, -90.0f, 50.0f, 50.0f, 0xFFFF00FF, FALSE);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    quad_at(200.0f, 30.0f, -95.0f, 50.0f, 50.0f, 0x00FFFFFF, FALSE); // the last one left no depth
    end();
    expect(30, 30, 0xFF0000, 0);
    expect(80, 80, 0xFF0000, 0);
    expect(130, 130, 0x00FF00, 0);
    expect(80, 20, 0x0000FF, 0);
    expect(140, 20, 0x0000FF, 0);
    expect(30, 100, 0xFFFFFF, 0);
    expect(30, 140, 0x000000, 0);
    expect(220, 20, 0xFFFF00, 0);
    expect(220, 50, 0x00FFFF, 0);
}

void scene_scissor_and_viewport(void) {
    begin(0x000000FF);
    GXSetScissor(100, 50, 200, 100);
    quad(0.0f, 0.0f, 640.0f, 448.0f, 0xFF8000FF);
    GXSetScissor(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
    GXSetViewport(400.0f, 200.0f, 160.0f, 112.0f, 0.0f, 1.0f); // a quarter of the size
    quad(0.0f, 0.0f, 320.0f, 224.0f, 0x0080FFFF);
    end();
    expect(99, 100, 0x000000, 0);
    expect(100, 100, 0xFF8000, 0);
    expect(299, 100, 0xFF8000, 0);
    expect(300, 100, 0x000000, 0);
    expect(200, 49, 0x000000, 0);
    expect(200, 50, 0xFF8000, 0);
    expect(200, 149, 0xFF8000, 0);
    expect(200, 150, 0x000000, 0);
    expect(401, 201, 0x0080FF, 0);
    expect(478, 254, 0x0080FF, 0);
    expect(482, 254, 0x000000, 0);
    expect(478, 258, 0x000000, 0);
}

void scene_lines(void) {
    begin(0x000000FF);
    GXSetLineWidth(24, GX_TO_ZERO); // 4 pixels
    GXBegin(GX_LINES, GX_VTXFMT0, 4);
    corner(20.0f, 50.0f, -1.0f, 0xFF0000FF, 0.0f, 0.0f, FALSE);
    corner(120.0f, 50.0f, -1.0f, 0xFF0000FF, 0.0f, 0.0f, FALSE);
    corner(200.0f, 20.0f, -1.0f, 0x00FF00FF, 0.0f, 0.0f, FALSE);
    corner(200.0f, 120.0f, -1.0f, 0x00FF00FF, 0.0f, 0.0f, FALSE);
    GXEnd();
    GXBegin(GX_LINESTRIP, GX_VTXFMT0, 3);
    corner(300.0f, 20.0f, -1.0f, 0x0000FFFF, 0.0f, 0.0f, FALSE);
    corner(400.0f, 20.0f, -1.0f, 0x0000FFFF, 0.0f, 0.0f, FALSE);
    corner(400.0f, 120.0f, -1.0f, 0x0000FFFF, 0.0f, 0.0f, FALSE);
    GXEnd();
    GXSetPointSize(60, GX_TO_ZERO); // 10 pixels
    GXBegin(GX_POINTS, GX_VTXFMT0, 1);
    corner(500.0f, 100.0f, -1.0f, 0xFFFFFFFF, 0.0f, 0.0f, FALSE);
    GXEnd();
    end();
    expect(70, 49, 0xFF0000, 0);
    expect(70, 50, 0xFF0000, 0);
    expect(70, 45, 0x000000, 0);
    expect(70, 54, 0x000000, 0);
    expect(199, 70, 0x00FF00, 0);
    expect(195, 70, 0x000000, 0);
    expect(204, 70, 0x000000, 0);
    expect(350, 20, 0x0000FF, 0);
    expect(400, 70, 0x0000FF, 0);
    expect(496, 96, 0xFFFFFF, 0);
    expect(503, 103, 0xFFFFFF, 0);
    expect(493, 100, 0x000000, 0);
    expect(507, 100, 0x000000, 0);
}

// ---- Scenes: textures ----

static u8 images[16][2048] __attribute__((aligned(32)));
static u16 palette[256] __attribute__((aligned(32)));

static u32 to_565(u32 c) {
    return (c >> 27 & 31) << 11 | (c >> 18 & 63) << 5 | (c >> 11 & 31);
}

static u32 to_5a3(u32 c) {
    if ((c & 0xFF) == 0xFF) {
        return 0x8000 | (c >> 27 & 31) << 10 | (c >> 19 & 31) << 5 | (c >> 11 & 31);
    }
    return (c >> 5 & 7) << 12 | (c >> 28 & 15) << 8 | (c >> 20 & 15) << 4 | (c >> 12 & 15);
}

static void put_texel(u8* image, u32 format, u32 width, u32 x, u32 y, u32 c) {
    u32 wide = ((y / 8) * (width / 8) + x / 8) * 32, flat = ((y / 4) * (width / 8) + x / 8) * 32;
    u32 small = ((y / 4) * (width / 4) + x / 4), inside = (y & 3) * 4 + (x & 3);
    u8* byte = &image[flat + (y & 3) * 8 + (x & 7)];
    u8* half = &image[small * 32 + inside * 2];
    u8* pair = &image[wide + ((y & 7) * 8 + (x & 7)) / 2];
    u32 value;

    switch (format) {
    case GX_TF_I4:
    case GX_TF_C4:
        value = format == GX_TF_I4 ? c >> 28 : c;
        *pair = x & 1 ? (*pair & 0xF0) | value : (*pair & 0x0F) | value << 4;
        break;
    case GX_TF_I8:
        *byte = c >> 24;
        break;
    case GX_TF_C8:
        *byte = c;
        break;
    case GX_TF_IA4:
        *byte = (c & 0xF0) | c >> 28;
        break;
    case GX_TF_IA8:
        half[0] = c;
        half[1] = c >> 24;
        break;
    case GX_TF_RGB565:
        *(u16*)half = to_565(c);
        break;
    case GX_TF_RGB5A3:
        *(u16*)half = to_5a3(c);
        break;
    case GX_TF_C14X2:
        *(u16*)half = c;
        break;
    case GX_TF_RGBA8:
        half = &image[small * 64 + inside * 2];
        half[0] = c;
        half[1] = c >> 24;
        half[32] = c >> 16;
        half[33] = c >> 8;
        break;
    }
}

// Four colors, one in each quarter.
static void make_quarters(u8* image, u32 format, u32 size, const u32* colors) {
    u32 x, y;
    for (y = 0; y < size; y++) {
        for (x = 0; x < size; x++) {
            put_texel(image, format, size, x, y, colors[(y >= size / 2) * 2 + (x >= size / 2)]);
        }
    }
}

static const u32 quarters[4] = { 0xFF0000FF, 0x00FF00FF, 0x0000FFFF, 0xC0C0C0FF };

static void expect_quarters(s32 x, s32 y, s32 size, const u32* colors, s32 tolerance) {
    s32 near = size / 4, far = size * 3 / 4;
    expect(x + near, y + near, colors[0] >> 8, tolerance);
    expect(x + far, y + near, colors[1] >> 8, tolerance);
    expect(x + near, y + far, colors[2] >> 8, tolerance);
    expect(x + far, y + far, colors[3] >> 8, tolerance);
}

void scene_texture_formats(void) {
    static const u8 formats[] = { GX_TF_I4, GX_TF_I8, GX_TF_IA4, GX_TF_IA8, GX_TF_RGB565, GX_TF_RGB5A3, GX_TF_RGBA8 };
    static const u32 grays[4] = { 0x111111FF, 0x444444FF, 0x999999FF, 0xEEEEEEFF };
    GXTexObj texture;
    u32 i;

    begin(0x000000FF);
    for (i = 0; i < ARRAY_COUNT(formats); i++) {
        const u32* colors = i < 4 ? grays : quarters;
        make_quarters(images[i], formats[i], 16, colors);
        DCStoreRange(images[i], sizeof(images[i]));
        GXInitTexObj(&texture, images[i], 16, 16, formats[i], GX_CLAMP, GX_CLAMP, GX_FALSE);
        use_texture(&texture, GX_REPLACE);
        textured_quad(10.0f + 80.0f * (f32)i, 10.0f, 64.0f, 64.0f, 0xFFFFFFFF);
        expect_quarters(10 + 80 * i, 10, 64, colors, i == 4 || i == 5 ? 7 : 0);
    }
    end();
}

void scene_palettes(void) {
    static const u8 formats[] = { GX_TF_C4, GX_TF_C8, GX_TF_C14X2 };
    static const u8 tables[] = { GX_TL_IA8, GX_TL_RGB565, GX_TL_RGB5A3 };
    static const u32 numbers[4] = { 3, 7, 12, 15 };
    static const u32 grays[4] = { 0x112233FF, 0x445566FF, 0x778899FF, 0xAABBCCFF };
    GXTexObj texture;
    GXTlutObj table;
    u32 i, j, k;

    begin(0x000000FF);
    for (i = 0; i < 3; i++) {
        make_quarters(images[i], formats[i], 16, numbers);
        DCStoreRange(images[i], sizeof(images[i]));
        for (j = 0; j < 3; j++) {
            // All use the same memory, one after the other.
            u32 expected[4];
            for (k = 0; k < 4; k++) {
                u32 c = j == 0 ? grays[k] : quarters[k];
                palette[numbers[k]] = j == 0 ? (c >> 24) | 0xFF00 : j == 1 ? to_565(c) : to_5a3(c);
                expected[k] = j == 0 ? (c >> 24) * 0x01010100u : c;
            }
            DCStoreRange(palette, sizeof(palette));
            GXInitTlutObj(&table, palette, tables[j], 16);
            GXLoadTlut(&table, GX_TLUT0 + j);
            GXInitTexObjCI(&texture, images[i], 16, 16, formats[i], GX_CLAMP, GX_CLAMP, GX_FALSE, GX_TLUT0 + j);
            use_texture(&texture, GX_REPLACE);
            textured_quad(10.0f + 80.0f * (f32)j, 10.0f + 80.0f * (f32)i, 64.0f, 64.0f, 0xFFFFFFFF);
            GXFlush(); // the commands so far read the palette
            expect_quarters(10 + 80 * j, 10 + 80 * i, 64, expected, 8);
        }
    }
    end();
}

// Compressed blocks: two colors and two mixes of them, or one mix and nothing.
void scene_compressed(void) {
    static const u32 colors[4] = { 0xFF0000FF, 0x0000FFFF, 0x9F005FFF, 0x5F009FFF };
    static const u32 mixed[4] = { 0x0000FFFF, 0xFF0000FF, 0x800080FF, 0x204000FF };
    GXTexObj texture;
    u32 kind, i;

    begin(0x204000FF);
    for (kind = 0; kind < 2; kind++) {
        u16* block = (u16*)images[kind];
        for (i = 0; i < 4; i++, block += 4) { // 8 by 8 texels in blocks of 4 by 4
            block[0] = kind == 0 ? 0xF800 : 0x001F;
            block[1] = kind == 0 ? 0x001F : 0xF800;
            block[2] = 0x5555 * i;
            block[3] = 0x5555 * i;
        }
        DCStoreRange(images[kind], sizeof(images[kind]));
        GXInitTexObj(&texture, images[kind], 8, 8, GX_TF_CMPR, GX_CLAMP, GX_CLAMP, GX_FALSE);
        use_texture(&texture, GX_REPLACE);
        GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
        textured_quad(10.0f + 80.0f * (f32)kind, 10.0f, 64.0f, 64.0f, 0xFFFFFFFF);
        expect_quarters(10 + 80 * kind, 10, 64, kind == 0 ? colors : mixed, 12);
    }
    end();
}

void scene_wrapping(void) {
    static const u8 modes[] = { GX_CLAMP, GX_REPEAT, GX_MIRROR };
    GXTexObj texture;
    u32 i;

    begin(0x000000FF);
    make_quarters(images[0], GX_TF_RGBA8, 16, quarters);
    DCStoreRange(images[0], sizeof(images[0]));
    for (i = 0; i < 3; i++) {
        f32 x = 10.0f + 200.0f * (f32)i;
        GXInitTexObj(&texture, images[0], 16, 16, GX_TF_RGBA8, modes[i], modes[i], GX_FALSE);
        GXInitTexObjLOD(&texture, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
        use_texture(&texture, GX_REPLACE);
        GXBegin(GX_QUADS, GX_VTXFMT0, 4); // coordinates from -1 to 2
        corner(x, 10.0f, -1.0f, ~0, -1.0f, -1.0f, TRUE);
        corner(x + 192.0f, 10.0f, -1.0f, ~0, 2.0f, -1.0f, TRUE);
        corner(x + 192.0f, 202.0f, -1.0f, ~0, 2.0f, 2.0f, TRUE);
        corner(x, 202.0f, -1.0f, ~0, -1.0f, 2.0f, TRUE);
        GXEnd();
    }
    end();
    expect(20, 20, 0xFF0000, 0);
    expect(190, 20, 0x00FF00, 0);
    expect(20, 190, 0x0000FF, 0);
    expect(74 + 40, 74 + 40, 0xC0C0C0, 0);
    expect(210 + 10, 20, 0xFF0000, 0);
    expect(210 + 40, 20, 0x00FF00, 0);
    expect(210 + 10, 10 + 40, 0x0000FF, 0);
    expect(210 + 138, 20, 0xFF0000, 0);
    expect(410 + 10, 20, 0xC0C0C0, 0);
    expect(410 + 40, 20, 0x0000FF, 0);
    expect(410 + 74, 10 + 74, 0xFF0000, 0);
    expect(410 + 138, 10 + 74, 0x00FF00, 0);
}

void scene_mipmaps(void) {
    static const u32 levels[4] = { 0xFF0000FF, 0x00FF00FF, 0x0000FFFF, 0xFFFFFFFF };
    GXTexObj texture;
    u8* image = images[0];
    u32 level, x, y;

    begin(0x000000FF);
    for (level = 0; level < 4; level++) { // 32, 16, 8 and 4 pixels
        u32 size = 32 >> level;
        for (y = 0; y < size; y++) {
            for (x = 0; x < size; x++) {
                put_texel(image, GX_TF_RGB565, size, x, y, levels[level]);
            }
        }
        image += size * size * 2;
    }
    DCStoreRange(images[0], 0x2000);
    GXInitTexObj(&texture, images[0], 32, 32, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_TRUE);
    GXInitTexObjLOD(&texture, GX_NEAR_MIP_NEAR, GX_NEAR, 0.0f, 3.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    use_texture(&texture, GX_REPLACE);
    textured_quad(10.0f, 10.0f, 32.0f, 32.0f, ~0);
    textured_quad(60.0f, 10.0f, 16.0f, 16.0f, ~0);
    textured_quad(110.0f, 10.0f, 8.0f, 8.0f, ~0);
    textured_quad(160.0f, 10.0f, 4.0f, 4.0f, ~0);
    GXInitTexObjLOD(&texture, GX_NEAR_MIP_NEAR, GX_NEAR, 0.0f, 3.0f, 1.0f, GX_FALSE, GX_FALSE, GX_ANISO_1); // one level up
    GXLoadTexObj(&texture, GX_TEXMAP0);
    textured_quad(10.0f, 60.0f, 32.0f, 32.0f, ~0);
    GXInitTexObjLOD(&texture, GX_NEAR_MIP_NEAR, GX_NEAR, 2.0f, 3.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1); // not below 2
    GXLoadTexObj(&texture, GX_TEXMAP0);
    textured_quad(60.0f, 60.0f, 32.0f, 32.0f, ~0);
    end();
    expect(20, 20, 0xFF0000, 0);
    expect(68, 18, 0x00FF00, 0);
    expect(113, 13, 0x0000FF, 0);
    expect(162, 12, 0xFFFFFF, 0);
    expect(20, 70, 0x00FF00, 0);
    expect(70, 70, 0x0000FF, 0);
}

// ---- Scenes: texture stages ----

static void color_inputs(GXTevStageID stage, u32 a, u32 b, u32 c, u32 d, u32 op, u32 bias, u32 scale, BOOL clamp) {
    GXSetTevColorIn(stage, a, b, c, d);
    GXSetTevColorOp(stage, op, bias, scale, clamp, GX_TEVPREV);
    GXSetTevAlphaIn(stage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
    GXSetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
}

void scene_stages(void) {
    static const u32 colors[4] = { 0x804020FF, 0x804020FF, 0x804020FF, 0x804020FF };
    GXTexObj texture;

    begin(0x000000FF);
    GXSetTevColor(GX_TEVREG0, gx_color(0xC8643200)); // 200, 100, 50
    GXSetTevColor(GX_TEVREG1, gx_color(0x64646400)); // 100
    GXSetTevColor(GX_TEVREG2, gx_color(0x000000C0));
    GXSetTevKColor(GX_KCOLOR0, gx_color(0x4080FF40));
    make_quarters(images[0], GX_TF_RGBA8, 16, colors);
    DCStoreRange(images[0], sizeof(images[0]));
    GXInitTexObj(&texture, images[0], 16, 16, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);

    // 0: texture times color
    use_texture(&texture, GX_MODULATE);
    textured_quad(10.0f, 10.0f, 40.0f, 40.0f, 0xFF8000FF);
    expect(30, 30, 0x802000, 1);
    // 1: texture times constant
    GXSetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_K0);
    color_inputs(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_KONST, GX_CC_ZERO, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    textured_quad(60.0f, 10.0f, 40.0f, 40.0f, ~0);
    expect(80, 30, 0x202020, 1);
    // 2: one component of a constant, and a fraction
    GXSetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_K0_G);
    color_inputs(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_KONST, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    textured_quad(110.0f, 10.0f, 40.0f, 40.0f, ~0);
    expect(130, 30, 0x808080, 1);
    GXSetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_1_4);
    textured_quad(160.0f, 10.0f, 40.0f, 40.0f, ~0);
    expect(180, 30, 0x404040, 1);
    // 4: a sum that is too large
    color_inputs(GX_TEVSTAGE0, GX_CC_RASC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    textured_quad(210.0f, 10.0f, 40.0f, 40.0f, 0x646464FF);
    expect(230, 30, 0xFFC896, 1);
    // 5: a difference
    color_inputs(GX_TEVSTAGE0, GX_CC_RASC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    textured_quad(260.0f, 10.0f, 40.0f, 40.0f, 0x323264FF);
    expect(280, 30, 0x963200, 1);
    // 6: bias and scale
    color_inputs(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC, GX_TEV_ADD, GX_TB_SUBHALF, GX_CS_SCALE_2, TRUE);
    textured_quad(310.0f, 10.0f, 40.0f, 40.0f, 0xC880A0FF);
    expect(330, 30, 0x900040, 2);
    color_inputs(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC, GX_TEV_ADD, GX_TB_ADDHALF, GX_CS_DIVIDE_2, TRUE);
    textured_quad(360.0f, 10.0f, 40.0f, 40.0f, 0xC80040FF);
    expect(380, 30, 0xA44060, 2);
    // 8: from one color to another
    color_inputs(GX_TEVSTAGE0, GX_CC_C0, GX_CC_C1, GX_CC_RASA, GX_CC_ZERO, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    textured_quad(410.0f, 10.0f, 40.0f, 40.0f, 0x00000040);
    expect(430, 30, 0xAF643F, 2);
    // 9: alpha as a color
    color_inputs(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ONE, GX_CC_A2, GX_CC_ZERO, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    textured_quad(460.0f, 10.0f, 40.0f, 40.0f, ~0);
    expect(480, 30, 0xC0C0C0, 1);

    // Two stages. The sum of the first one is beyond white: 200 + 100, less 100.
    GXSetNumTevStages(2);
    GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    color_inputs(GX_TEVSTAGE0, GX_CC_RASC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, FALSE);
    color_inputs(GX_TEVSTAGE1, GX_CC_C1, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    textured_quad(10.0f, 60.0f, 40.0f, 40.0f, 0x646464FF);
    expect(30, 80, 0xC86432, 1);
    // The same number as a factor loses what is above 255: 300 becomes 44.
    color_inputs(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_CPREV, GX_CC_ONE, GX_CC_ZERO, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    textured_quad(60.0f, 60.0f, 40.0f, 40.0f, 0x646464FF);
    expect(80, 80, 0x2CC896, 1);
    // A register in between.
    color_inputs(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
    color_inputs(GX_TEVSTAGE1, GX_CC_C2, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    textured_quad(110.0f, 60.0f, 40.0f, 40.0f, 0x101010FF);
    expect(130, 80, 0x905030, 1);
    // Comparisons
    GXSetNumTevStages(1);
    color_inputs(GX_TEVSTAGE0, GX_CC_RASC, GX_CC_C1, GX_CC_ONE, GX_CC_ZERO, GX_TEV_COMP_RGB8_GT, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    textured_quad(160.0f, 60.0f, 40.0f, 40.0f, 0x656463FF);
    expect(180, 80, 0xFF0000, 0);
    color_inputs(GX_TEVSTAGE0, GX_CC_RASC, GX_CC_C1, GX_CC_ONE, GX_CC_ZERO, GX_TEV_COMP_R8_EQ, GX_TB_ZERO, GX_CS_SCALE_1, TRUE);
    textured_quad(210.0f, 60.0f, 40.0f, 40.0f, 0x640000FF);
    expect(230, 80, 0xFFFFFF, 0);
    // Channels in another order
    GXSetTevSwapModeTable(GX_TEV_SWAP2, GX_CH_BLUE, GX_CH_RED, GX_CH_GREEN, GX_CH_ALPHA);
    GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP2);
    GXSetTevOp(GX_TEVSTAGE0, GX_REPLACE);
    textured_quad(260.0f, 60.0f, 40.0f, 40.0f, ~0);
    expect(280, 80, 0x208040, 1);
    end();
}

void scene_alpha_test(void) {
    static const struct {
        u8 first, reference, join, second, limit, alpha, visible;
    } cases[] = {
        { GX_GREATER, 128, GX_AOP_AND, GX_ALWAYS, 0, 129, 1 }, { GX_GREATER, 128, GX_AOP_AND, GX_ALWAYS, 0, 128, 0 },
        { GX_GEQUAL, 128, GX_AOP_AND, GX_ALWAYS, 0, 128, 1 },  { GX_GEQUAL, 128, GX_AOP_AND, GX_ALWAYS, 0, 127, 0 },
        { GX_EQUAL, 77, GX_AOP_AND, GX_ALWAYS, 0, 77, 1 },     { GX_EQUAL, 77, GX_AOP_AND, GX_ALWAYS, 0, 78, 0 },
        { GX_NEQUAL, 77, GX_AOP_AND, GX_ALWAYS, 0, 78, 1 },    { GX_LESS, 10, GX_AOP_OR, GX_GREATER, 200, 201, 1 },
        { GX_LESS, 10, GX_AOP_OR, GX_GREATER, 200, 100, 0 },   { GX_GREATER, 10, GX_AOP_XOR, GX_GREATER, 200, 201, 0 },
        { GX_GREATER, 10, GX_AOP_XOR, GX_GREATER, 200, 11, 1 }, { GX_NEVER, 0, GX_AOP_AND, GX_ALWAYS, 0, 255, 0 },
        { GX_LEQUAL, 10, GX_AOP_XNOR, GX_LEQUAL, 200, 201, 1 }, { GX_NEVER, 0, GX_AOP_OR, GX_ALWAYS, 0, 0, 1 },
    };
    u32 i;
    begin(0x000000FF);
    for (i = 0; i < ARRAY_COUNT(cases); i++) {
        f32 x = 10.0f + 40.0f * (f32)i;
        GXSetAlphaCompare(cases[i].first, cases[i].reference, cases[i].join, cases[i].second, cases[i].limit);
        quad(x, 10.0f, 30.0f, 30.0f, 0xFFFFFF00 | cases[i].alpha);
        expect(25 + 40 * i, 25, cases[i].visible ? 0xFFFFFF : 0, 0);
    }
    end();
}

void scene_blending(void) {
    begin(0x406080FF);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    quad(10.0f, 10.0f, 40.0f, 40.0f, 0xFF000080);
    expect(30, 30, 0xA0303F, 2);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_ONE, GX_LO_CLEAR);
    quad(60.0f, 10.0f, 40.0f, 40.0f, 0x202020FF);
    expect(80, 30, 0x6080A0, 1);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_ONE, GX_LO_CLEAR);
    quad(110.0f, 10.0f, 40.0f, 40.0f, 0xFF404080);
    expect(130, 30, 0xC080A0, 2);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_ZERO, GX_BL_SRCCOL, GX_LO_CLEAR);
    quad(160.0f, 10.0f, 40.0f, 40.0f, 0x80FF00FF);
    expect(180, 30, 0x206000, 1);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_INVDSTCOL, GX_BL_ZERO, GX_LO_CLEAR);
    quad(210.0f, 10.0f, 40.0f, 40.0f, ~0);
    expect(230, 30, 0xBF9F7F, 1);
    GXSetBlendMode(GX_BM_SUBTRACT, GX_BL_ZERO, GX_BL_ZERO, GX_LO_CLEAR);
    quad(260.0f, 10.0f, 40.0f, 40.0f, 0x105090FF);
    expect(280, 30, 0x301000, 0);
    // The picture has no alpha, which reads as 1.
    GXSetBlendMode(GX_BM_BLEND, GX_BL_DSTALPHA, GX_BL_INVDSTALPHA, GX_LO_CLEAR);
    quad(310.0f, 10.0f, 40.0f, 40.0f, 0x12345600);
    expect(330, 30, 0x123456, 0);
    GXSetColorUpdate(GX_FALSE);
    GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    quad(360.0f, 10.0f, 40.0f, 40.0f, ~0);
    GXSetColorUpdate(GX_TRUE);
    expect(380, 30, 0x406080, 0);
    end();
}

// ---- Scenes: the vertex stage ----

static void use_perspective(void) {
    Mtx44 projection;
    C_MTXPerspective(projection, 90.0f, 1.0f, 1.0f, 100.0f);
    GXSetProjection(projection, GX_PERSPECTIVE);
}

void scene_perspective(void) {
    Mtx move;
    begin(0x000000FF);
    use_perspective();
    PSMTXTrans(move, 0.0f, 0.0f, -10.0f);
    GXLoadPosMtxImm(move, GX_PNMTX0);
    // At distance 10 the view reaches from -10 to 10. Up is up.
    quad_at(-5.0f, 0.0f, 0.0f, 5.0f, 5.0f, 0xFF0000FF, FALSE);
    end();
    expect(319 - 80, 223 - 56, 0xFF0000, 0);
    expect(319 - 158, 223 - 2, 0xFF0000, 0);
    expect(319 - 158, 223 - 110, 0xFF0000, 0);
    expect(319 - 162, 223 - 56, 0x000000, 0);
    expect(319 - 80, 223 - 114, 0x000000, 0);
    expect(319 - 80, 226, 0x000000, 0);
    expect(322, 223 - 56, 0x000000, 0);
}

void scene_fog(void) {
    static const u8 types[] = { GX_FOG_LINEAR, GX_FOG_EXPONENT, GX_FOG_EXPONENT2, GX_FOG_REVERSEEXP, GX_FOG_REVERSEXP2 };
    static const f32 depths[] = { -5.0f, -30.0f, -50.0f, -70.0f, -95.0f };
    u32 i, j;
    begin(0x000000FF);
    use_perspective();
    for (i = 0; i < ARRAY_COUNT(types); i++) {
        GXSetFog(types[i], 10.0f, 90.0f, 1.0f, 100.0f, gx_color(0xFF8000FF));
        for (j = 0; j < ARRAY_COUNT(depths); j++) {
            f32 z = depths[j], far = (-z - 10.0f) / 80.0f, t;
            f32 left = (-0.9f + 0.36f * (f32)j) * -z, top = (0.9f - 0.36f * (f32)i) * -z, size = 0.2f * -z;
            far = far < 0.0f ? 0.0f : far > 1.0f ? 1.0f : far;
            switch (types[i]) {
            case GX_FOG_EXPONENT: t = 1.0f - (f32)pow(2.0, -8.0f * far); break;
            case GX_FOG_EXPONENT2: t = 1.0f - (f32)pow(2.0, -8.0f * far * far); break;
            case GX_FOG_REVERSEEXP: t = (f32)pow(2.0, -8.0f * (1.0f - far)); break;
            case GX_FOG_REVERSEXP2: t = (f32)pow(2.0, -8.0f * (1.0f - far) * (1.0f - far)); break;
            default: t = far; break;
            }
            quad_at(left, top - size, z, size, size, 0x0000FFFF, FALSE);
            expect(320 + (s32)((-0.8f + 0.36f * (f32)j) * 320.0f), 224 - (s32)((0.8f - 0.36f * (f32)i) * 224.0f),
                   mix_colors(0x0000FF, 0xFF8000, t), 4);
        }
    }
    end();
}

static void lit_quad(f32 x, f32 y, f32 size, f32 nx, f32 ny, f32 nz, u32 color) {
    u32 i;
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    for (i = 0; i < 4; i++) {
        GXPosition3f32(x + (i == 1 || i == 2 ? size : 0.0f), y + (i >= 2 ? size : 0.0f), -1.0f);
        GXNormal3f32(nx, ny, nz);
        GXColor1u32(color);
    }
    GXEnd();
}

void scene_lighting(void) {
    GXLightObj light;
    f32 distance, cosine;

    begin(0x000000FF);
    vertex_format(TRUE, TRUE, FALSE);
    GXSetChanAmbColor(GX_COLOR0A0, gx_color(0x202020FF));
    GXSetChanMatColor(GX_COLOR0A0, gx_color(0xFF8040FF));

    // From far away, straight onto the picture.
    GXInitLightAttn(&light, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
    GXInitLightPos(&light, 0.0f, 0.0f, 1.0e6f);
    GXInitLightDir(&light, 0.0f, 0.0f, -1.0f);
    GXInitLightColor(&light, gx_color(0xA0A0A0FF));
    GXLoadLightObjImm(&light, GX_LIGHT0);
    GXSetChanCtrl(GX_COLOR0A0, GX_TRUE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
    lit_quad(10.0f, 10.0f, 40.0f, 0.0f, 0.0f, 1.0f, ~0);
    expect(30, 30, 0xC0C0C0, 2);
    lit_quad(60.0f, 10.0f, 40.0f, 0.0f, 0.8660254f, 0.5f, ~0);
    expect(80, 30, 0x707070, 2);
    lit_quad(110.0f, 10.0f, 40.0f, 0.0f, 0.0f, -1.0f, ~0);
    expect(130, 30, 0x202020, 1);
    // Normals are made as long as they have to be.
    lit_quad(160.0f, 10.0f, 40.0f, 0.0f, 0.0f, 0.25f, 0x8040FFFF);
    expect(180, 30, 0x6030C0, 2);
    // The color of the material, and a light that also takes away.
    GXSetChanCtrl(GX_COLOR0A0, GX_TRUE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT0, GX_DF_SIGN, GX_AF_NONE);
    lit_quad(210.0f, 10.0f, 40.0f, 0.0f, 0.0f, 1.0f, ~0);
    expect(230, 30, 0xC06030, 2);
    lit_quad(260.0f, 10.0f, 40.0f, 0.0f, 0.0f, -1.0f, ~0);
    expect(280, 30, 0x000000, 0);
    // The vertex color as ambient light.
    GXSetChanCtrl(GX_COLOR0A0, GX_TRUE, GX_SRC_VTX, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_CLAMP, GX_AF_NONE);
    lit_quad(310.0f, 10.0f, 40.0f, 0.0f, 0.0f, 1.0f, 0x808080FF);
    expect(330, 30, 0x804020, 2);

    // A spotlight 50 in front of (100, 150), fading with distance and angle.
    GXInitLightAttn(&light, 0.0f, 0.0f, 1.0f, 0.5f, 0.01f, 0.0f);
    GXInitLightPos(&light, 100.0f, 150.0f, 49.0f);
    GXInitLightDir(&light, 0.0f, 0.0f, -1.0f);
    GXInitLightColor(&light, gx_color(0xFFFFFFFF));
    GXLoadLightObjImm(&light, GX_LIGHT1);
    GXSetChanAmbColor(GX_COLOR0A0, gx_color(0x000000FF));
    GXSetChanMatColor(GX_COLOR0A0, gx_color(0xFFFFFFFF));
    GXSetChanCtrl(GX_COLOR0A0, GX_TRUE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT1, GX_DF_CLAMP, GX_AF_SPOT);
    {
        // Light is calculated at the corners, so tiny quads show it at one place.
        static const s16 places[] = { 100, 130, 160, 220 };
        u32 i;
        for (i = 0; i < ARRAY_COUNT(places); i++) {
            f32 side = (f32)places[i] - 100.0f, bright;
            distance = __builtin_sqrtf(side * side + 2500.0f);
            cosine = 50.0f / distance;
            bright = cosine * cosine / (0.5f + 0.01f * distance) * cosine;
            lit_quad((f32)places[i] - 2.0f, 148.0f, 4.0f, 0.0f, 0.0f, 1.0f, ~0);
            expect(places[i], 150, mix_colors(0, 0xFFFFFF, bright > 1.0f ? 1.0f : bright), 5);
        }
    }

    // A highlight, brightest where the normal points between the light and the viewer.
    GXInitLightAttn(&light, 0.0f, 0.0f, 1.0f, 8.0f, 0.0f, -7.0f); // shininess 16
    GXInitSpecularDir(&light, 0.0f, 0.0f, -1.0f);
    GXInitLightColor(&light, gx_color(0xFFFFFFFF));
    GXLoadLightObjImm(&light, GX_LIGHT2);
    GXSetChanCtrl(GX_COLOR0A0, GX_TRUE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT2, GX_DF_NONE, GX_AF_SPEC);
    lit_quad(10.0f, 200.0f, 40.0f, 0.0f, 0.0f, 1.0f, ~0);
    expect(30, 220, 0xFFFFFF, 2);
    cosine = 0.9f;
    lit_quad(60.0f, 200.0f, 40.0f, 0.0f, 0.4358899f, cosine, ~0);
    expect(80, 220, mix_colors(0, 0xFFFFFF, cosine * cosine / (8.0f - 7.0f * cosine * cosine)), 3);
    end();
}

void scene_texture_matrices(void) {
    GXTexObj texture;
    Mtx matrix, second;

    begin(0x000000FF);
    make_quarters(images[0], GX_TF_RGBA8, 16, quarters);
    DCStoreRange(images[0], sizeof(images[0]));
    GXInitTexObj(&texture, images[0], 16, 16, GX_TF_RGBA8, GX_REPEAT, GX_REPEAT, GX_FALSE);
    use_texture(&texture, GX_REPLACE);

    // Moved by half: the quarters change places.
    PSMTXTrans(matrix, 0.5f, 0.0f, 0.0f);
    GXLoadTexMtxImm(matrix, GX_TEXMTX0, GX_MTX2x4);
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2X4, GX_TG_TEX0, GX_TEXMTX0);
    textured_quad(10.0f, 10.0f, 64.0f, 64.0f, ~0);
    expect(26, 26, 0x00FF00, 0);
    expect(58, 26, 0xFF0000, 0);
    expect(26, 58, 0xC0C0C0, 0);

    // Coordinates from the position: 128 pixels are one turn.
    PSMTXScale(matrix, 1.0f / 128.0f, 1.0f / 128.0f, 1.0f);
    GXLoadTexMtxImm(matrix, GX_TEXMTX1, GX_MTX2x4);
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2X4, GX_TG_POS, GX_TEXMTX1);
    textured_quad(128.0f, 0.0f, 128.0f, 128.0f, ~0);
    expect(128 + 32, 32, 0xFF0000, 0);
    expect(128 + 96, 32, 0x00FF00, 0);
    expect(128 + 32, 96, 0x0000FF, 0);

    // Divided by a third coordinate.
    PSMTXScale(matrix, 1.0f, 1.0f, 2.0f);
    GXLoadTexMtxImm(matrix, GX_TEXMTX2, GX_MTX3x4);
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX3X4, GX_TG_TEX0, GX_TEXMTX2);
    textured_quad(300.0f, 10.0f, 64.0f, 64.0f, ~0);
    expect(316, 26, 0xFF0000, 0);
    expect(356, 66, 0xFF0000, 0);

    // The way games do reflections: from the normal, with a second matrix that brings
    // -1 to 1 into the picture.
    vertex_format(TRUE, TRUE, FALSE);
    PSMTXIdentity(matrix);
    GXLoadTexMtxImm(matrix, GX_TEXMTX3, GX_MTX3x4);
    PSMTXScale(second, 0.5f, -0.5f, 0.0f);
    second[0][3] = second[1][3] = 0.5f;
    second[2][3] = 1.0f;
    GXLoadTexMtxImm(second, GX_PTTEXMTX0, GX_MTX3x4);
    GXSetTexCoordGen2(GX_TEXCOORD0, GX_TG_MTX3X4, GX_TG_NRM, GX_TEXMTX3, GX_TRUE, GX_PTTEXMTX0);
    lit_quad(400.0f, 10.0f, 40.0f, -1.0f, 1.0f, 1.0f, ~0); // up and left
    expect(420, 30, 0xFF0000, 0);
    lit_quad(450.0f, 10.0f, 40.0f, 5.0f, 5.0f, 5.0f, ~0);
    expect(470, 30, 0x00FF00, 0);
    lit_quad(500.0f, 10.0f, 40.0f, -1.0f, -1.0f, 1.0f, ~0);
    expect(520, 30, 0x0000FF, 0);
    end();
}

// ---- Scenes: display lists ----

#define GRID 8

static struct {
    f32 position[2][(GRID + 1) * (GRID + 1)][3];
    u32 color[GRID + 2];
    s16 fixed[(GRID + 1) * (GRID + 1)][2];
    u8 list[0x600];
} grid __attribute__((aligned(32)));

static u8* put16(u8* out, u32 value) {
    out[0] = value >> 8;
    out[1] = value;
    return out + 2;
}

// Strips over a grid of squares. Every row has a color.
static u32 make_grid(u32 command, BOOL matrices) {
    u8* out = grid.list;
    u32 x, y, side;
    for (y = 0; y < GRID; y++) {
        *out++ = command;
        out = put16(out, (GRID + 1) * 2);
        for (x = 0; x <= GRID; x++) {
            for (side = 0; side < 2; side++) {
                if (matrices) {
                    *out++ = x < GRID / 2 ? GX_PNMTX0 : GX_PNMTX1;
                }
                out = put16(out, (y + side) * (GRID + 1) + x);
                *out++ = y;
            }
        }
    }
    while ((out - grid.list) & 31) {
        *out++ = 0;
    }
    DCStoreRange(grid.list, sizeof(grid.list));
    return out - grid.list;
}

static void set_grid(u32 which, f32 left, f32 top, f32 size) {
    u32 i;
    for (i = 0; i < (GRID + 1) * (GRID + 1); i++) {
        grid.position[which][i][0] = left + (f32)(i % (GRID + 1)) * size;
        grid.position[which][i][1] = top + (f32)(i / (GRID + 1)) * size;
        grid.position[which][i][2] = -1.0f;
    }
    DCStoreRange(grid.position[which], sizeof(grid.position[which]));
}

static void set_grid_colors(u32 seed) {
    u32 i;
    for (i = 0; i < GRID; i++) {
        grid.color[i] = ((i * 30 + seed) & 0xFF) << 24 | (255 - i * 30) << 16 | (seed * 3 & 0xFF) << 8 | 0xFF;
    }
    DCStoreRange(grid.color, sizeof(grid.color));
}

static void expect_grid(s32 left, s32 top, s32 size) {
    expect(left + size / 2, top + size / 2, grid.color[0] >> 8, 0);
    expect(left + size * 7 + size / 2, top + size * 3 + size / 2, grid.color[3] >> 8, 0);
    expect(left + size * 4 + size / 2, top + size * 7 + size / 2, grid.color[7] >> 8, 0);
}

static void use_grid(u32 which) {
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_INDEX16);
    GXSetVtxDesc(GX_VA_CLR0, GX_INDEX8);
    GXSetVtxAttrFmt(GX_VTXFMT1, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT1, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GXSetArray(GX_VA_POS, grid.position[which], 12);
    GXSetArray(GX_VA_CLR0, grid.color, 4);
}

static u32 frame_number;

// The test calls this many times. A model stands still first, then its colors change, then
// its shape changes in every frame, alternating between two arrays, then it rests again.
void scene_display_lists(void) {
    static u32 size;
    u32 frame = frame_number++, which = 0;
    f32 left = 40.0f;
    if (frame == 0) {
        size = make_grid(GX_TRIANGLESTRIP | GX_VTXFMT1, FALSE);
        set_grid(0, left, 60.0f, 16.0f);
        set_grid_colors(5);
    }
    if (frame == 3) {
        set_grid_colors(90);
    }
    if (frame >= 6 && frame < 20) {
        which = frame & 1;
        left = 40.0f + 10.0f * (f32)frame;
        set_grid(which, left, 60.0f, 16.0f);
    } else if (frame >= 20) {
        which = 1;
        left = 230.0f;
    }
    begin(0x000000FF);
    use_grid(which);
    GXSetCullMode(GX_CULL_FRONT); // these strips run the other way
    GXCallDisplayList(grid.list, size);
    end();
    expect_grid((s32)left, 60, 16);
    expect((s32)left - 2, 100, 0, 0);
}

// Both halves of the grid follow a matrix of their own.
void scene_bones(void) {
    Mtx move;
    u32 size = make_grid(GX_TRIANGLESTRIP | GX_VTXFMT1, TRUE);
    set_grid(0, 0.0f, 0.0f, 16.0f);
    set_grid_colors(40);
    begin(0x000000FF);
    use_grid(0);
    GXSetVtxDesc(GX_VA_PNMTXIDX, GX_DIRECT);
    PSMTXTrans(move, 100.0f, 50.0f, 0.0f);
    GXLoadPosMtxImm(move, GX_PNMTX0);
    PSMTXTrans(move, 200.0f, 90.0f, 0.0f);
    GXLoadPosMtxImm(move, GX_PNMTX1);
    GXCallDisplayList(grid.list, size);
    end();
    expect(100 + 8, 50 + 8, grid.color[0] >> 8, 0);
    expect(100 + 40, 50 + 7 * 16 + 8, grid.color[7] >> 8, 0);
    expect(200 + 4 * 16 + 8, 90 + 8, grid.color[0] >> 8, 0);
    expect(200 + 7 * 16 + 8, 90 + 7 * 16 + 8, grid.color[7] >> 8, 0);
    expect(200 + 8, 90 + 7 * 16 + 8, 0, 0);
}

// ---- Scenes: copies of the picture ----

// In the middle of the game's heap, which has nothing there yet.
static u8 (*const copied)[640 * 480 * 2] = (void*)0x00C00000;

void scene_copy(void) {
    GXTexObj texture;
    begin(0x202020FF);
    quad(0.0f, 0.0f, 320.0f, 224.0f, 0xFF0000FF);
    quad(320.0f, 0.0f, 320.0f, 224.0f, 0x00FF00FF);
    quad(0.0f, 224.0f, 320.0f, 224.0f, 0x0000FFFF);
    GXSetTexCopySrc(0, 0, 640, 448);
    GXSetTexCopyDst(640, 448, GX_TF_RGB565, GX_FALSE);
    GXSetCopyClear(gx_color(0x000000FF), 0xFFFFFF);
    GXCopyTex(copied[0], GX_TRUE); // and clear
    GXSetTexCopyDst(320, 224, GX_TF_RGB565, GX_TRUE); // half the size
    quad(0.0f, 0.0f, 640.0f, 448.0f, 0x808080FF);
    quad(320.0f, 0.0f, 320.0f, 448.0f, 0xFFFF00FF);
    GXCopyTex(copied[1], GX_TRUE);
    GXPixModeSync();
    GXInvalidateTexAll();

    GXInitTexObj(&texture, copied[0], 640, 448, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
    use_texture(&texture, GX_REPLACE);
    textured_quad(100.0f, 100.0f, 160.0f, 112.0f, ~0);
    GXInitTexObj(&texture, copied[1], 320, 224, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GXLoadTexObj(&texture, GX_TEXMAP0);
    textured_quad(300.0f, 100.0f, 160.0f, 112.0f, ~0);
    end();
    expect(50, 50, 0x000000, 0);
    expect(140, 128, 0xFF0000, 0);
    expect(220, 128, 0x00FF00, 0);
    expect(140, 184, 0x0000FF, 0);
    expect(220, 184, 0x202020, 0);
    expect(340, 128, 0x808080, 0);
    expect(420, 184, 0xFFFF00, 0);
}

// The game copies to the same address twice in a frame, first half the size and then all of it.
void scene_copies_of_two_sizes(void) {
    GXTexObj texture;
    begin(0x202020FF);
    quad(0.0f, 0.0f, 320.0f, 448.0f, 0xFF0000FF);
    quad(320.0f, 0.0f, 320.0f, 448.0f, 0x00FF00FF);
    GXSetTexCopySrc(0, 0, 640, 448);
    GXSetTexCopyDst(320, 224, GX_TF_RGB565, GX_TRUE);
    GXCopyTex(copied[0], GX_FALSE);
    GXPixModeSync();
    GXInvalidateTexAll();
    GXInitTexObj(&texture, copied[0], 320, 224, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
    use_texture(&texture, GX_REPLACE);
    textured_quad(0.0f, 0.0f, 640.0f, 224.0f, ~0);

    use_colors();
    quad(320.0f, 224.0f, 320.0f, 224.0f, 0x0000FFFF);
    GXSetTexCopyDst(640, 448, GX_TF_RGB565, GX_FALSE);
    GXCopyTex(copied[0], GX_FALSE);
    GXPixModeSync();
    GXInvalidateTexAll();
    GXInitTexObj(&texture, copied[0], 640, 448, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
    use_texture(&texture, GX_REPLACE);
    textured_quad(0.0f, 224.0f, 160.0f, 224.0f, ~0);
    end();
    expect(100, 100, 0xFF0000, 0);
    expect(500, 100, 0x00FF00, 0);
    expect(40, 280, 0xFF0000, 0);
    expect(120, 280, 0x00FF00, 0);
    expect(120, 400, 0x0000FF, 0);
    expect(240, 400, 0xFF0000, 0);
    expect(500, 400, 0x0000FF, 0);
}

// The page leaves out frames where a device is too slow to draw all of them. What the game draws
// only once to keep a copy must not get lost with them.
void scene_skipped_frames(void) {
    GXTexObj texture;
    gpu_skip_frame(TRUE);
    begin(0x202020FF);
    quad(0.0f, 0.0f, 320.0f, 448.0f, 0xFF0000FF);
    GXDrawDone();
    quad(320.0f, 0.0f, 320.0f, 448.0f, 0x00FF00FF);
    GXSetTexCopySrc(0, 0, 640, 448);
    GXSetTexCopyDst(640, 448, GX_TF_RGB565, GX_FALSE);
    GXCopyTex(copied[2], GX_TRUE);
    GXPixModeSync();
    end();

    gpu_skip_frame(FALSE);
    begin(0x000040FF);
    GXInitTexObj(&texture, copied[2], 640, 448, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
    use_texture(&texture, GX_REPLACE);
    textured_quad(100.0f, 100.0f, 160.0f, 112.0f, ~0);
    end();

    gpu_skip_frame(TRUE);
    begin(0xFFFFFFFF);
    quad(0.0f, 0.0f, 640.0f, 448.0f, 0xFFFF00FF);
    end();
    gpu_skip_frame(FALSE);
    expect(50, 50, 0x000040, 0);
    expect(140, 150, 0xFF0000, 0);
    expect(220, 150, 0x00FF00, 0);
}

// The way the game makes shadows: the red channel in 4 bits, read back through a palette.
void scene_shadow(void) {
    static u16 shades[16] __attribute__((aligned(32)));
    GXTexObj texture;
    GXTlutObj table;
    u32 i;

    begin(0x000000FF);
    quad(0.0f, 0.0f, 128.0f, 256.0f, 0x40FFFFFF);
    quad(128.0f, 0.0f, 128.0f, 256.0f, 0xF00000FF);
    GXSetTexCopySrc(0, 0, 256, 256);
    GXSetTexCopyDst(256, 256, GX_CTF_R4, GX_FALSE);
    GXSetCopyClear(gx_color(0xFFFFFFFF), 0xFFFFFF);
    GXCopyTex(copied[0], GX_TRUE);
    GXPixModeSync();
    for (i = 0; i < 16; i++) {
        shades[i] = (i * 0x11) << 8 | 0x00; // black, the number as alpha
    }
    DCStoreRange(shades, sizeof(shades));
    GXInitTlutObj(&table, shades, GX_TL_IA8, 16);
    GXLoadTlut(&table, GX_TLUT0);
    GXInitTexObjCI(&texture, copied[0], 256, 256, GX_TF_C4, GX_CLAMP, GX_CLAMP, GX_FALSE, GX_TLUT0);
    use_texture(&texture, GX_REPLACE);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    textured_quad(20.0f, 20.0f, 200.0f, 200.0f, ~0);
    end();
    expect(70, 120, 0xBBBBBB, 1); // 4 of 15
    expect(170, 120, 0x000000, 1);
    expect(230, 120, 0xFFFFFF, 0);
}

void scene_indirect(void) {
    static const u32 offsets[4] = { 0x80808080, 0x84848480, 0x80808084, 0x84848484 };
    static const f32 matrix[2][3] = { { 0.5f, 0.0f, 0.0f }, { 0.0f, 0.5f, 0.0f } };
    GXTexObj texture, offset;
    u32 x, y;

    begin(0x000000FF);
    // 32 by 32 texels: red is the column, green the row.
    for (y = 0; y < 32; y++) {
        for (x = 0; x < 32; x++) {
            put_texel(images[0], GX_TF_RGBA8, 32, x, y, (x * 8) << 24 | (y * 8) << 16 | 0xFF);
        }
    }
    DCStoreRange(images[0], 0x1000);
    // The offsets are 0 or 4, in alpha for columns and in intensity for rows.
    make_quarters(images[4], GX_TF_IA8, 16, offsets);
    DCStoreRange(images[4], sizeof(images[4]));
    GXInitTexObj(&texture, images[0], 32, 32, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GXInitTexObj(&offset, images[4], 16, 16, GX_TF_IA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GXInitTexObjLOD(&texture, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GXInitTexObjLOD(&offset, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    use_texture(&texture, GX_REPLACE);
    GXLoadTexObj(&offset, GX_TEXMAP1);
    GXSetNumIndStages(1);
    GXSetIndTexOrder(GX_IND_TEX_STAGE_0, GX_TEXCOORD0, GX_TEXMAP1);
    GXSetIndTexCoordScale(GX_IND_TEX_STAGE_0, GX_ITS_2, GX_ITS_2);
    GXSetIndTexMtx(GX_ITM_0, matrix, 1); // times 2: one step is one texel
    GXSetTevIndWarp(GX_TEVSTAGE0, GX_IND_TEX_STAGE_0, GX_TRUE, GX_FALSE, GX_ITM_0);
    textured_quad(10.0f, 10.0f, 320.0f, 320.0f, ~0); // 10 pixels per texel
    end();
    expect(10 + 45, 10 + 45, 0x202000, 0);             // texel 4, 4
    expect(10 + 205, 10 + 45, 0xA04000, 0);            // texel 20, 4: 4 rows down
    expect(10 + 45, 10 + 205, 0x40A000, 0);            // texel 4, 20: 4 columns right
    expect(10 + 205, 10 + 205, 0xC0C000, 0);           // both
}
