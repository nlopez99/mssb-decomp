// Plain versions of the functions in port/src/host that use vectors to change the game's state. Online
// play uses them where a processor's vectors do not calculate exactly, see `careful` in
// port/include/host.h. The compiler never turns them into vectors. The tests compare both versions,
// which have to agree in every bit.
#include "C3/frustum.h"
#include "Dolphin/mtxext.h"

// ---- Matrices ----

void port_concat_plainly(const Mtx a, const Mtx b, Mtx out) {
    Mtx result; // because `out` may be one of the others
    int i, j;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 4; j++) {
            result[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
        }
        result[i][2] += a[i][3] * 0.0f; // like the original
        result[i][3] += a[i][3];
    }
    PSMTXCopy(result, out);
}

// ---- What is in the picture ----

// The first part of fn_800B7D3C in src/C3/frustum.c. Returns 1 if a corner of the box is in the
// picture, 0 if all are beyond the same border, and -1 if the corners alone do not tell.
s32 port_test_corners_plainly(const Mtx m, const Vec* corners, const Frustum* frustum) {
    u32 all = 0x3F, any = 0, i;
    for (i = 0; i < 8; i++) {
        Vec eye, screen;
        u32 sides;
        PSMTXMultVecArray(m, &corners[i], &eye, 1);
        PSMTX44MultVecArray(frustum->projection, &eye, &screen, 1);
        sides = (screen.x < -1.0f) | (screen.x > 1.0f) << 1 | (screen.y < -1.0f) << 2 | (screen.y > 1.0f) << 3 |
                (eye.z < frustum->nearZ) << 4 | (eye.z > frustum->farZ) << 5;
        if (sides == 0) {
            return 1;
        }
        all &= sides;
        any |= sides;
    }
    if ((all & 0x30) == 0x10 || (all & 0x30) == 0x20) {
        return 0;
    }
    // Behind the camera, left and right change places.
    if (!(any & 0x20) && ((all & 3) == 1 || (all & 3) == 2 || (all & 12) == 4 || (all & 12) == 8)) {
        return 0;
    }
    return -1;
}

// ---- Vertices of characters ----
//
// Each has a position and a normal, six numbers in one of two formats.

static f32 load_number(const void* vertex, u32 n, BOOL shorts) {
    return shorts ? ((const s16*)vertex)[n] : ((const f32*)vertex)[n];
}

static void store_number(void* vertex, u32 n, BOOL shorts, f32 value) {
    if (shorts) {
        ((s16*)vertex)[n] = value >= 32767.0f ? 32767 : value <= -32768.0f ? -32768 : (s16)value;
    } else {
        ((f32*)vertex)[n] = value;
    }
}

static void transform(const Mtx m, const void* vertex, BOOL shorts, f32 scale, f32* out) {
    f32 v[6];
    u32 n;
    for (n = 0; n < 6; n++) {
        v[n] = load_number(vertex, n, shorts);
    }
    for (n = 0; n < 3; n++) {
        out[n] = m[n][0] * v[0] + m[n][1] * v[1] + m[n][2] * v[2] + m[n][3] * scale;
        out[n + 3] = m[n][0] * v[3] + m[n][1] * v[4] + m[n][2] * v[5];
    }
}

void port_skin_one_plainly(const Mtx m, const u8* from, u8* to, u32 count, f32 scale, BOOL shorts) {
    u32 stride = shorts ? 12 : 24, n;
    for (; count > 0; count--, from += stride, to += stride) {
        f32 moved[6];
        transform(m, from, shorts, scale, moved);
        for (n = 0; n < 6; n++) {
            store_number(to, n, shorts, moved[n]);
        }
    }
}

void port_skin_two_plainly(const Mtx m0, const Mtx m1, const u8* weights, const u8* from, u8* to, u32 count, f32 scale,
                           BOOL shorts) {
    u32 stride = shorts ? 12 : 24, n;
    for (; count > 0; count--, from += stride, to += stride, weights += 2) {
        f32 first[6], second[6];
        transform(m0, from, shorts, scale, first);
        transform(m1, from, shorts, scale, second);
        for (n = 0; n < 6; n++) {
            store_number(to, n, shorts, first[n] * (weights[0] * (1.0f / 256)) + second[n] * (weights[1] * (1.0f / 256)));
        }
    }
}

void port_skin_add_plainly(const Mtx m, const u8* weights, const u16* indices, const u8* from, u8* to, u32 count, f32 scale,
                           BOOL shorts) {
    u32 stride = shorts ? 12 : 24, n;
    for (; count > 0; count--, from += stride, weights++, indices++) {
        u8* target = to + *indices * stride;
        f32 moved[6];
        transform(m, from, shorts, scale, moved);
        for (n = 0; n < 6; n++) {
            store_number(target, n, shorts, moved[n] * (*weights * (1.0f / 256)) + load_number(target, n, shorts));
        }
    }
}
