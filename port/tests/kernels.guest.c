// Checks the port's faster replacements against plain code or the game's original function.
#include "check.h"

#include "C3/frustum.h"
#include "Dolphin/mtx.h"
#include "Dolphin/mtxext.h"
#include "Unknown/File_0x800a64e0.h"
#include "math.h"
#include "musyx/musyx_priv.h"

// The functions with vectors in port/src/host have to agree in every bit with the plain ones in
// port/src/guest/plain.c, on every processor: before the game starts, online play asks for that.
BOOL port_be_careful(BOOL always);

// Numbers of all sizes, also some that not all processors can keep in vectors.
static f32 any_number(void) {
    union { u32 bits; f32 value; } number;
    u32 kind = next_random() % 8;
    number.bits = next_random() << 16 ^ next_random();
    if (kind < 5) { // from 2^-27 to 2^4, with a sign
        number.bits = (number.bits & 0x80FFFFFF) + ((100 + next_random() % 31) << 23 & 0x7F000000);
    } else if (kind == 5) { // below 2^-94
        number.bits &= 0x8FFFFFFF;
    } else if (kind == 6) {
        number.bits &= 0x80000000;
    } else {
        number.value = 1.0f;
    }
    return number.value;
}

static void any_matrix(Mtx m) {
    int i;
    for (i = 0; i < 12; i++) {
        m[0][i] = any_number();
    }
}

// With numbers on both sides of the limit from which vectors are exact everywhere. Many of their
// products differ in the last digit only, which makes the differences as small as possible.
static void smallest_matrix(Mtx m) {
    static const f32 sizes[4] = {0x1p-49f, 0x1p-50f, 0x1p-52f, 0x1p-54f};
    f32 size = sizes[next_random() % 4];
    int i;
    for (i = 0; i < 12; i++) {
        f32 number = size * (1.0f + (next_random() % 4) * 0x1p-23f);
        m[0][i] = next_random() % 8 == 0 ? 0.0f : next_random() & 1 ? number : -number;
    }
}

// ---- Matrices ----

static void random_matrix(Mtx m) {
    int i;
    for (i = 0; i < 12; i++) {
        m[0][i] = next_float(-4.0f, 4.0f);
    }
}

static f64 row_times(const f32* row, f64 x, f64 y, f64 z, f64 w) { return row[0] * x + row[1] * y + row[2] * z + row[3] * w; }

void test_matrix_products(void) {
    Mtx a, b, out;
    Vec v = { 1.5f, -2.0f, 3.25f }, result;
    int row, column, round;
    check_seed = 1;
    for (round = 0; round < 20; round++) {
        random_matrix(a);
        random_matrix(b);
        PSMTXConcat(a, b, out);
        for (row = 0; row < 3; row++) {
            for (column = 0; column < 4; column++) {
                CHECK_NEAR(out[row][column], row_times(a[row], b[0][column], b[1][column], b[2][column], column == 3), 1e-4);
            }
        }
        PSMTXMultVec(a, &v, &result);
        CHECK_NEAR(result.y, row_times(a[1], v.x, v.y, v.z, 1), 1e-4);
        PSMTXMultVecSR(a, &v, &result);
        CHECK_NEAR(result.z, row_times(a[2], v.x, v.y, v.z, 0), 1e-4);
        // The game passes the same object for input and output.
        PSMTXCopy(a, out);
        PSMTXConcat(out, b, out);
        CHECK_NEAR(out[2][3], row_times(a[2], b[0][3], b[1][3], b[2][3], 1), 1e-4);
        PSMTXCopy(b, out);
        PSMTXConcat(a, out, out);
        CHECK_NEAR(out[1][0], row_times(a[1], b[0][0], b[1][0], b[2][0], 0), 1e-4);
        result = v;
        PSMTXMultVec(a, &result, &result);
        CHECK_NEAR(result.x, row_times(a[0], v.x, v.y, v.z, 1), 1e-4);
    }
}

void port_concat_plainly(const Mtx a, const Mtx b, Mtx out);

void test_matrix_products_plainly(void) {
    Mtx a, b, out, expected;
    int round;
    check_seed = 7;
    for (round = 0; round < 6000; round++) {
        port_be_careful(round & 1);
        if (round % 3 == 0) {
            smallest_matrix(a);
            smallest_matrix(b);
        } else {
            any_matrix(a);
            any_matrix(b);
        }
        if (round % 100 == 0) {
            a[round % 3][3] = __builtin_inff();
        }
        port_concat_plainly(a, b, expected);
        PSMTXConcat(a, b, out);
        CHECK(memcmp(out, expected, sizeof(out)) == 0);
        PSMTXConcat(a, b, b);
        CHECK(memcmp(b, expected, sizeof(b)) == 0);
    }
    port_be_careful(FALSE);
}

s32 port_test_corners(const Mtx m, const Vec* corners, const Frustum* frustum);
s32 port_test_corners_plainly(const Mtx m, const Vec* corners, const Frustum* frustum);

void test_corners(void) {
    u32 round, i, results[3] = {0};
    Mtx m;
    Vec corners[8];
    check_seed = 8;
    for (round = 0; round < 20000; round++) {
        f32 size = next_float(0.1f, round & 1 ? 40.0f : 4.0f);
        s32 result, expected;
        port_be_careful(round & 2);
        fn_800B806C(3, 0.0f, 0.75f, next_float(-0.6f, -0.4f), next_float(0.4f, 0.6f), 1.0f, 100.0f, next_float(0.5f, 2.0f));
        random_matrix(m);
        m[0][3] = next_float(-60.0f, 60.0f);
        m[1][3] = next_float(-60.0f, 60.0f);
        m[2][3] = next_float(-20.0f, 120.0f);
        for (i = 0; i < 8; i++) {
            corners[i].x = i & 1 ? size : -size;
            corners[i].y = i & 2 ? size : -size;
            corners[i].z = i & 4 ? size : -size;
        }
        if (round % 5 == 0) {
            any_matrix(m);
            corners[round / 5 % 8].x = any_number();
        }
        result = port_test_corners(m, corners, &lbl_803CB1FC[3]);
        expected = port_test_corners_plainly(m, corners, &lbl_803CB1FC[3]);
        CHECK(result == expected);
        results[expected + 1]++;
    }
    CHECK(results[0] > 500 && results[1] > 2000 && results[2] > 2000);

    // All corners are the same point next to a border, where the last digit decides.
    port_be_careful(FALSE);
    results[1] = results[2] = 0;
    for (round = 0; round < 6000; round++) {
        Frustum frustum = {0};
        f32 *row = frustum.projection[round & 1], *depth = frustum.projection[3];
        Vec eye;
        s32 result, expected;
        f64 border;
        random_matrix(m);
        for (i = 0; i < 24; i++) {
            (&corners[0].x)[i] = i < 3 ? next_float(-10.0f, 10.0f) : (&corners[0].x)[i - 3];
        }
        PSMTXMultVecArray(m, corners, &eye, 1);
        frustum.nearZ = eye.z - (round % 3 == 0 ? 0.0f : 1.0f);
        frustum.farZ = eye.z + (round % 3 == 1 ? 0.0f : 1.0f);
        for (i = 0; i < 3; i++) {
            row[i] = next_float(-1.0f, 1.0f);
            depth[i] = next_float(-1.0f, 1.0f);
        }
        depth[3] = 50.0f;
        border = row_times(depth, eye.x, eye.y, eye.z, 1);
        row[3] = (round & 2 ? border : -border) - row_times(row, eye.x, eye.y, eye.z, 0);
        result = port_test_corners(m, corners, &frustum);
        expected = port_test_corners_plainly(m, corners, &frustum);
        CHECK(result == expected);
        results[expected + 1]++;
    }
    CHECK(results[1] > 1000 && results[2] > 1000);
}

void test_matrix_inverse(void) {
    Mtx a, inverse, out;
    int row, column, round;
    check_seed = 2;
    for (round = 0; round < 20; round++) {
        random_matrix(a);
        a[0][0] += 9.0f;
        a[1][1] += 9.0f;
        a[2][2] += 9.0f;
        CHECK(PSMTXInverse(a, inverse) == 1);
        PSMTXConcat(a, inverse, out);
        for (row = 0; row < 3; row++) {
            for (column = 0; column < 4; column++) {
                CHECK_NEAR(out[row][column], row == column, 2e-5);
            }
        }
    }
    memset(a, 0, sizeof(a));
    CHECK(PSMTXInverse(a, inverse) == 0);
}

void test_rotations(void) {
    Mtx m, other;
    Vec x = { 1.0f, 0.0f, 0.0f }, y = { 0.0f, 1.0f, 0.0f }, axis = { 0.0f, 0.0f, 2.0f }, out;
    Quaternion q = { 0.0f, 0.0f, 0.70710678f, 0.70710678f }, r = { 0.70710678f, 0.0f, 0.0f, 0.70710678f }, product;
    Mtx44 projection, copy;
    int i;

    PSMTXRotTrig(m, 'Z', 1.0f, 0.0f); // 90 degrees
    PSMTXMultVec(m, &x, &out);
    CHECK_NEAR(out.x, 0.0, 1e-6);
    CHECK_NEAR(out.y, 1.0, 1e-6);
    PSMTXRotTrig(m, 'x', 1.0f, 0.0f);
    PSMTXMultVec(m, &y, &out);
    CHECK_NEAR(out.z, 1.0, 1e-6);
    PSMTXRotAxisRad(m, &axis, 1.57079633f);
    PSMTXQuat(other, &q);
    for (i = 0; i < 12; i++) {
        CHECK_NEAR(m[0][i], other[0][i], 1e-6);
    }
    PSQUATMultiply(&q, &r, &product); // r first, then q
    PSMTXQuat(m, &product);
    PSMTXMultVec(m, &y, &out);
    CHECK_NEAR(out.z, 1.0, 1e-6);
    PSVECCrossProduct(&x, &y, &out);
    CHECK(out.x == 0.0f && out.y == 0.0f && out.z == 1.0f);
    PSVECNormalize(&axis, &out);
    CHECK_NEAR(out.z, 1.0, 1e-6);

    C_MTXPerspective(projection, 60.0f, 4.0f / 3.0f, 1.0f, 100.0f);
    PSMTX44Identity(copy);
    PSMTX44Concat(copy, projection, copy);
    CHECK(memcmp(copy, projection, sizeof(copy)) == 0);
    out.x = 1.0f, out.y = 2.0f, out.z = -100.0f;
    PSMTX44MultVec(projection, &out, &out);
    CHECK_NEAR(out.z, 0.0, 1e-6); // the far plane
}

// The console refines an estimate to get a root, which gives NaN where an exact root is infinite.
// The game's comparisons take another way with NaN than with infinity.
void test_extreme_lengths(void) {
    Vec zero = { 0.0f, 0.0f, 0.0f }, endless = { __builtin_inff(), 0.0f, 0.0f }, out;
    Mtx away, m;

    CHECK(PSVECMag(&zero) == 0.0f);
    CHECK(__builtin_isnan(PSVECMag(&endless)));
    CHECK(__builtin_isnan(PSVECDistance(&zero, &endless)));
    CHECK(__builtin_isnan(dolsqrtf(endless.x)) && __builtin_isnan(dolsqrtf2(endless.x)));
    PSVECNormalize(&zero, &out);
    CHECK(__builtin_isnan(out.x));
    PSMTXTrans(away, endless.x, 0.0f, 0.0f);
    PSMTXConcat(away, away, m); // An infinite distance leaves the rotation alone.
    CHECK(m[0][0] == 1.0f && m[0][1] == 0.0f);
}

// ---- Skinning ----

void port_skin_one_floats(Mtx m, void* src, void* dst, u32 count, f32 scale);
void port_skin_two_floats(Mtx m0, Mtx m1, void* weights, void* src, void* dst, u32 count, f32 scale);
void port_skin_add_floats(Mtx m, void* weights, void* indices, void* src, void* dst, u32 count, f32 scale);
void port_skin_one_shorts(Mtx m, void* src, void* dst, u32 count, f32 scale);
void port_skin_two_shorts(Mtx m0, Mtx m1, void* weights, void* src, void* dst, u32 count, f32 scale);
void port_skin_add_shorts(Mtx m, void* weights, void* indices, void* src, void* dst, u32 count, f32 scale);

#define VERTICES 9

static f64 skinned(Mtx m, const f64* vertex, int component, f64 scale) {
    BOOL position = component < 3;
    const f64* v = position ? vertex : vertex + 3;
    return row_times(m[component % 3], v[0], v[1], v[2], position ? scale : 0.0);
}

void test_skinning_floats(void) {
    Mtx a, b;
    f32 in[VERTICES + 1][6], out[VERTICES + 1][6];
    u8 weights[VERTICES * 2];
    u16 indices[VERTICES];
    u32 i, c;
    check_seed = 3;
    random_matrix(a);
    random_matrix(b);
    for (i = 0; i < VERTICES; i++) {
        for (c = 0; c < 6; c++) {
            in[i][c] = next_float(-10.0f, 10.0f);
        }
        weights[i * 2] = next_random();
        weights[i * 2 + 1] = 255 - weights[i * 2];
        indices[i] = VERTICES - 1 - i;
    }
    memset(out, 0, sizeof(out));
    out[VERTICES][0] = 77.0f;
    port_skin_one_floats(a, in, out, VERTICES, 1.0f);
    for (i = 0; i < VERTICES * 6; i++) {
        f64 vertex[6];
        for (c = 0; c < 6; c++) {
            vertex[c] = in[i / 6][c];
        }
        CHECK_NEAR(out[i / 6][i % 6], skinned(a, vertex, i % 6, 1.0), 1e-4);
    }
    CHECK(out[VERTICES][0] == 77.0f);
    port_skin_two_floats(a, b, weights, in, out, VERTICES, 1.0f);
    for (i = 0; i < VERTICES * 6; i++) {
        f64 vertex[6];
        for (c = 0; c < 6; c++) {
            vertex[c] = in[i / 6][c];
        }
        CHECK_NEAR(out[i / 6][i % 6], (skinned(a, vertex, i % 6, 1.0) * weights[i / 6 * 2] +
                                       skinned(b, vertex, i % 6, 1.0) * weights[i / 6 * 2 + 1]) / 256.0, 1e-4);
    }
    memset(out, 0, sizeof(out));
    port_skin_add_floats(a, weights, indices, in, out, VERTICES, 1.0f);
    port_skin_add_floats(b, weights + 1, indices, in, out, VERTICES, 1.0f);
    for (i = 0; i < VERTICES * 6; i++) {
        f64 vertex[6];
        for (c = 0; c < 6; c++) {
            vertex[c] = in[i / 6][c];
        }
        CHECK_NEAR(out[indices[i / 6]][i % 6], (skinned(a, vertex, i % 6, 1.0) * weights[i / 6] +
                                                skinned(b, vertex, i % 6, 1.0) * weights[1 + i / 6]) / 256.0, 1e-4);
    }
}

void test_skinning_shorts(void) {
    Mtx a, b;
    s16 in[VERTICES + 1][6], out[VERTICES + 1][6];
    u8 weights[VERTICES * 2];
    u16 indices[VERTICES];
    u32 i, c;
    check_seed = 4;
    random_matrix(a);
    random_matrix(b);
    for (i = 0; i < VERTICES; i++) {
        for (c = 0; c < 6; c++) {
            in[i][c] = next_random() % 4000 - 2000;
        }
        weights[i * 2] = next_random();
        weights[i * 2 + 1] = 255 - weights[i * 2];
        indices[i] = i;
    }
    in[4][0] = 32767; // results that do not fit
    in[5][1] = -32768;
    memset(out, 0, sizeof(out));
    out[VERTICES][0] = 77;
    port_skin_one_shorts(a, in, out, VERTICES, 256.0f);
    for (i = 0; i < VERTICES * 6; i++) {
        f64 vertex[6], expected;
        for (c = 0; c < 6; c++) {
            vertex[c] = in[i / 6][c];
        }
        expected = skinned(a, vertex, i % 6, 256.0);
        expected = expected > 32767.0 ? 32767.0 : expected < -32768.0 ? -32768.0 : expected;
        CHECK_NEAR(out[i / 6][i % 6], expected, 1.01);
    }
    CHECK(out[VERTICES][0] == 77);
    port_skin_two_shorts(a, b, weights, in, out, VERTICES, 256.0f);
    for (i = 0; i < 4 * 6; i++) {
        f64 vertex[6];
        for (c = 0; c < 6; c++) {
            vertex[c] = in[i / 6][c];
        }
        CHECK_NEAR(out[i / 6][i % 6], (skinned(a, vertex, i % 6, 256.0) * weights[i / 6 * 2] +
                                       skinned(b, vertex, i % 6, 256.0) * weights[i / 6 * 2 + 1]) / 256.0, 1.01);
    }
    memset(out, 0, sizeof(out));
    port_skin_add_shorts(a, weights, indices, in, out, VERTICES, 256.0f);
    for (i = 0; i < 4 * 6; i++) {
        f64 vertex[6];
        for (c = 0; c < 6; c++) {
            vertex[c] = in[i / 6][c];
        }
        CHECK_NEAR(out[i / 6][i % 6], skinned(a, vertex, i % 6, 256.0) * weights[i / 6] / 256.0, 1.01);
    }
}

void port_skin_one_plainly(Mtx m, void* src, void* dst, u32 count, f32 scale, BOOL shorts);
void port_skin_two_plainly(Mtx m0, Mtx m1, void* weights, void* src, void* dst, u32 count, f32 scale, BOOL shorts);
void port_skin_add_plainly(Mtx m, void* weights, void* indices, void* src, void* dst, u32 count, f32 scale, BOOL shorts);

#define SKIN(kind, ...) (shorts ? port_skin_##kind##_shorts(__VA_ARGS__) : port_skin_##kind##_floats(__VA_ARGS__))

void test_skinning_plainly(void) {
    static union { f32 floats[41][6]; s16 shorts[41][6]; u32 words[41 * 6]; } in, out, expected;
    static u8 weights[80];
    static u16 indices[40];
    Mtx a, b;
    u32 round, count, i;
    check_seed = 6;
    for (round = 0; round < 1200; round++) {
        BOOL shorts = round & 1;
        f32 scale = shorts ? 256.0f : 1.0f;
        port_be_careful(round & 2);
        if (round % 5 == 0) {
            random_matrix(a);
            random_matrix(b);
        } else {
            any_matrix(a);
            any_matrix(b);
        }
        a[round % 3][3] = round % 7 == 0 ? 300.0f : a[round % 3][3]; // does not fit into shorts
        for (i = 0; i < 41 * 6; i++) {
            in.floats[0][i] = any_number();
            if (shorts) {
                in.words[i] = next_random() << 16 ^ next_random();
            }
            expected.words[i] = out.words[i] = i << 16 ^ i;
        }
        for (i = 0; i < 80; i++) {
            weights[i] = next_random();
            indices[i / 2] = next_random() % 41;
        }
        count = next_random() % 41;
        SKIN(one, a, &in, &out, count, scale);
        port_skin_one_plainly(a, &in, &expected, count, scale, shorts);
        CHECK(memcmp(&out, &expected, sizeof(out)) == 0);
        SKIN(add, b, weights, indices, &in, &out, count, scale);
        port_skin_add_plainly(b, weights, indices, &in, &expected, count, scale, shorts);
        CHECK(memcmp(&out, &expected, sizeof(out)) == 0);
        SKIN(two, a, b, weights, &in, &out, count, scale);
        port_skin_two_plainly(a, b, weights, &in, &expected, count, scale, shorts);
        CHECK(memcmp(&out, &expected, sizeof(out)) == 0);
    }
    port_be_careful(FALSE);
}

// ---- Compressed files ----

static struct {
    u8* out;
    u32 word, used;
} writer;

// Values fill each 32-bit word from its low end. One that spans two words has its high bits in
// the first.
static void put_bits(u32 value, u32 count) {
    u32 room = 32 - writer.used;
    if (count > room) {
        if (room) {
            writer.word |= value >> (count - room) << writer.used;
        }
        *(u32*)writer.out = writer.word;
        writer.out += 4;
        count -= room;
        writer.word = value & ((1 << count) - 1);
        writer.used = count;
    } else {
        writer.word |= writer.used < 32 ? value << writer.used : 0;
        writer.used += count;
    }
}

static u32 compress(const u8* in, u32 size, u8* out, u32 backBits, u32 countBits) {
    u32 at = 0;
    writer.out = out;
    writer.word = writer.used = 0;
    while (at < size) {
        u32 best = 0, bestBack = 0, back;
        for (back = 1; back <= at && back <= 1u << backBits; back++) {
            u32 length = 0;
            while (at + length < size && length < (1u << countBits) + 1 && in[at + length] == in[at + length - back]) {
                length++;
            }
            if (length > best) {
                best = length;
                bestBack = back;
            }
        }
        if (best >= 2) {
            put_bits(0, 1);
            put_bits(bestBack - 1, backBits);
            put_bits(best - 2, countBits);
            at += best;
        } else {
            put_bits(1, 1);
            put_bits(in[at++], 8);
        }
    }
    *(u32*)writer.out = writer.word;
    return writer.out + 4 - out;
}

void test_unpacking(void) {
    static u8 in[6000], packed[8000], original[6010], fast[6010];
    static const u8 formats[][2] = { { 11, 4 }, { 14, 5 }, { 8, 8 } };
    u32 f, i;
    check_seed = 5;
    for (i = 0; i < sizeof(in); i++) {
        // Runs, repeated phrases and noise.
        in[i] = i % 1000 < 200 ? 7 : i % 1000 < 700 ? "The bases are loaded. "[i % 22] : next_random();
    }
    for (f = 0; f < 3; f++) {
        AssetLoadInstructions file;
        u32 constants = formats[f][1] << 8 | formats[f][0];
        u32 size = compress(in, sizeof(in), packed, formats[f][0], formats[f][1]);
        file.compressionConstants = constants;
        file.compressionFlag = 1;
        file.originalDiskSize = sizeof(in);
        file.compressedSize = size;
        memset(original, 0xEE, sizeof(original));
        memset(fast, 0xEE, sizeof(fast));
        SetReadParameters(&file, packed, original, FALSE);
        DecompressDiskData();
        CHECK(memcmp(in, original, sizeof(in)) == 0 && original[6000] == 0xEE);
        port_memory_to_aram(0x123456, packed, size);
        CHECK(port_aram_unpack(fast, 0x123456, size, sizeof(in), constants));
        CHECK(memcmp(in, fast, sizeof(in)) == 0 && fast[6000] == 0xEE);
        CHECK(!port_aram_unpack(fast, 0x123456, size / 2, sizeof(in), constants)); // truncated
    }
}

// ---- Sound ----

static void set_word(u16* to, u32 value) {
    to[0] = value >> 16;
    to[1] = value;
}

static _PB voice;
static _SPB studioSettings;
static s32 studio[480], surround[160], auxiliary[960];
static s16 soundOut[320];

// The commands of a frame with one studio, like salBuildCommandList writes them.
static void mix_voice(void) {
    static u16 list[64];
    u16* c = list;
    *c++ = 0, set_word(c, (u32)&studioSettings), c += 2;
    *c++ = 2, set_word(c, (u32)&voice), c += 2;
    *c++ = 3;
    *c++ = 4, set_word(c, (u32)auxiliary), set_word(c + 2, (u32)(auxiliary + 480)), c += 4;
    *c++ = 6, set_word(c, (u32)studio), c += 2;
    *c++ = 17, set_word(c, (u32)surround), c += 2;
    *c++ = 9, set_word(c, (u32)studio), c += 2;
    *c++ = 14, set_word(c, (u32)surround), set_word(c + 2, (u32)soundOut), c += 4;
    *c++ = 15;
    port_dsp_run(list);
}

static void start_voice(u32 format, u32 current, u32 end, u32 ratio) {
    memset(&voice, 0, sizeof(voice));
    voice.state = 1;
    voice.addr.format = format;
    set_word(&voice.addr.currentAddressHi, current);
    set_word(&voice.addr.endAddressHi, end);
    set_word(&voice.src.ratioHi, ratio);
    voice.coefSelect = 2;
    voice.ve.currentVolume = 0x7FFF;
    voice.mix.vL = 0x7FFF;
    voice.mix.vR = 0x4000;
    voice.mixerCtrl = 3;
}

void test_voice_16_bit(void) {
    static s16 samples[400];
    u32 i;
    for (i = 0; i < 400; i++) {
        samples[i] = (s16)(10000.0f * sinf(i * 0.1f));
    }
    port_memory_to_aram(0x2000, samples, sizeof(samples));
    start_voice(0xA, 0x1000, 0x1000 + 399, 0x10000);
    mix_voice();
    for (i = 8; i < 160; i++) {
        // The filter delays the voice by two samples. Right comes before left.
        CHECK_NEAR(soundOut[i * 2 + 1], samples[i - 2], 3.0);
        CHECK_NEAR(soundOut[i * 2], samples[i - 2] / 2, 3.0);
    }
    CHECK(voice.addr.currentAddressLo == 0x1000 + 160);
    CHECK_NEAR((s16)voice.dpop.aL, samples[157], 3.0);

    // One octave down, to the end of the sample. Each step reads half a sample.
    start_voice(0xA, 0x1000, 0x1000 + 59, 0x8000);
    mix_voice();
    for (i = 16; i < 110; i += 2) {
        CHECK_NEAR(soundOut[i * 2 + 1], (s32)(10000.0 * sinf((i / 2 - 2.5f) * 0.1f)), 30.0);
    }
    CHECK(voice.state == 0 && soundOut[159 * 2 + 1] == 0);
}

void test_voice_changes(void) {
    static s16 samples[160];
    static u16 updates[4] = { 7, 0, 0, 0 }; // stop
    u32 i;
    for (i = 0; i < 160; i++) {
        samples[i] = 8000;
    }
    port_memory_to_aram(0, samples, sizeof(samples));
    start_voice(0xA, 0, 159, 0x10000);
    voice.mixerCtrl = 0x3 | 0x8 | 0x10; // both sides with a ramp, and an auxiliary bus
    voice.mix.vL = 0;
    voice.mix.vDeltaL = 100;
    voice.mix.vR = 0x7FFF;
    voice.mix.vAuxAL = 0x4000;
    voice.srcSelect = 2;
    voice.update.updNum[4] = 1;
    set_word(&voice.update.dataHi, (u32)updates);
    for (i = 0; i < 160; i++) {
        auxiliary[480 + i] = 1000; // comes back from the game's reverb
    }
    set_word(&studioSettings.dpopRHi, 160);
    studioSettings.dpopRDelta = -1;
    mix_voice();
    memset(&studioSettings, 0, sizeof(studioSettings));
    memset(auxiliary + 480, 0, 480 * 4);
    CHECK_NEAR(soundOut[1], 1000, 2.0);
    CHECK_NEAR(soundOut[100 * 2 + 1], 1000 + 8000 * 100 * 100 / 32768, 2.0);
    CHECK_NEAR(soundOut[100 * 2], 8000 + 60, 2.0);
    CHECK_NEAR(soundOut[130 * 2 + 1], 1000, 0.0); // stopped after 4 ms
    CHECK_NEAR(auxiliary[50], 4000, 2.0);
    CHECK(voice.mix.vL == 12800 && voice.state == 0);
}

void test_voice_adpcm(void) {
    static u8 file[24] = { 0x13, 0x17, 0x9F, 0x20, 0, 0, 0, 0, 0x02, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44 };
    s32 expected[40], y1 = 0, y2 = 0;
    u32 i;
    static const s16 weights[2][2] = { { 0, 0 }, { 1800, -500 } };
    port_memory_to_aram(0x400, file, sizeof(file));
    start_voice(0, 0x802, 0x81F, 0x10000);
    voice.adpcm.pred_scale = file[0];
    voice.adpcm.a[0][0] = weights[0][0];
    voice.adpcm.a[0][1] = weights[0][1];
    voice.adpcm.a[1][0] = weights[1][0];
    voice.adpcm.a[1][1] = weights[1][1];
    voice.srcSelect = 2;
    voice.addr.loopFlag = 1;
    set_word(&voice.addr.loopAddressHi, 0x814);
    voice.adpcmLoop.loop_pred_scale = 0x02;
    for (i = 0; i < 40; i++) {
        // 28 samples, then the last 12 of them again
        u32 at = i < 28 ? i / 14 * 16 + 2 + i % 14 : 0x14 + (i - 28);
        u8 header = file[at / 16 * 8];
        s32 nibble = at & 1 ? file[at / 2] & 15 : file[at / 2] >> 4;
        const s16* w = weights[header >> 4];
        if (i == 28) {
            y1 = y2 = 0;
        }
        nibble = nibble > 7 ? nibble - 16 : nibble;
        expected[i] = (nibble << (header & 15)) + ((1024 + w[0] * y1 + w[1] * y2) >> 11);
        y2 = y1;
        y1 = expected[i];
    }
    mix_voice();
    for (i = 0; i < 40; i++) {
        CHECK_NEAR(soundOut[i * 2 + 1], expected[i], 2.0); // rounded down by two volumes
    }
}

// ---- Reverb ----

// What the original does with one channel, sample by sample.
//
// The points and lengths of a delay line are byte offsets.
static void delayStep(s32* point, s32 length) {
  *point += sizeof(f32);
  if (*point == length) {
    *point = 0;
  }
}

static f32* delayAt(f32* inputs, s32 point) { return (f32*)((u8*)inputs + point); }

static f32 combFilter(_SND_REVHI_DELAYLINE* line, f32 coefficient, f32 input) {
  *delayAt(line->inputs, line->inPoint) = coefficient * line->lastOutput + input;
  line->lastOutput = *delayAt(line->inputs, line->outPoint);
  delayStep(&line->inPoint, line->length);
  delayStep(&line->outPoint, line->length);
  return line->lastOutput;
}

static f32 allPassFilter(_SND_REVHI_DELAYLINE* line, f32 coefficient, f32 input) {
  f32 stored = coefficient * line->lastOutput + input;
  f32 output = line->lastOutput - coefficient * stored;
  *delayAt(line->inputs, line->inPoint) = stored;
  line->lastOutput = *delayAt(line->inputs, line->outPoint);
  delayStep(&line->inPoint, line->length);
  delayStep(&line->outPoint, line->length);
  return output;
}

static void plain_reverb(s32* samples, SND_AUX_REVERBHI* rev, s32 channel) {
  _SND_REVHI_WORK* rv = &rev->rv;
  _SND_REVHI_DELAYLINE* ap = &rv->AP[channel * 3];
  _SND_REVHI_DELAYLINE* comb = &rv->C[channel * 3];
  const f32* coefficients = &rv->combCoef[channel * 3];
  f32 wet = rv->level * 0.6f;
  f32 dry = 0.6f - wet;
  u32 i;

  for (i = 0; i < 160; ++i) {
    f32 input = samples[i];
    f32 delayed = input;
    f32 sum;

    if (rv->preDelayTime != 0) {
      f32* line = rv->preDelayLine[channel];
      f32* point = rv->preDelayPtr[channel];
      delayed = *point;
      *point++ = input;
      if (point == line + (rv->preDelayTime - 1)) {
        point = line;
      }
      // The original stores the new pointer 0x1B8 bytes into the delay line, not in
      // preDelayPtr, so the line never advances. Kept so the effect sounds the same.
      *(f32**)((u8*)line + 0x1B8) = point;
    }

    sum = combFilter(&comb[0], coefficients[0], delayed);
    sum += combFilter(&comb[1], coefficients[1], delayed);
    sum += combFilter(&comb[2], coefficients[2], delayed);
    sum = allPassFilter(&ap[0], rv->allPassCoeff, sum);
    sum = allPassFilter(&ap[1], rv->allPassCoeff, sum) * 0.3f;
    sum += rv->damping * rv->lpLastout[channel];
    rv->lpLastout[channel] = sum;
    sum = allPassFilter(&ap[2], rv->allPassCoeff, sum);
    samples[i] = (s32)(wet * sum + dry * input);
  }
}

bool32 ReverbHICreate(_SND_REVHI_WORK* rev, f32 coloration, f32 time, f32 mix, f32 damping, f32 preDelay, f32 crosstalk);
void ReverbHICallback(s32* left, s32* right, s32* surround, SND_AUX_REVERBHI* rev);

static f32 lines[2][30000];
static f32* freeLine;

static void* take_line(u32 size) {
    f32* line = freeLine;
    freeLine += size / sizeof(f32);
    return line;
}

// Compares everything that the two versions keep for the next block.
static u32 reverb_differences(SND_AUX_REVERBHI* a, SND_AUX_REVERBHI* b) {
    u32 i, differences = 0;
    for (i = 0; i < 18; i++) {
        _SND_REVHI_DELAYLINE *x = &a->rv.AP[i], *y = &b->rv.AP[i]; // C follows
        differences += x->inPoint != y->inPoint || x->outPoint != y->outPoint;
        differences += memcmp(&x->lastOutput, &y->lastOutput, sizeof(f32)) != 0;
    }
    return differences + (memcmp(a->rv.lpLastout, b->rv.lpLastout, sizeof(a->rv.lpLastout)) != 0);
}

// Like a long silence. AP and C are 18 lines in a row.
static void fade_out(SND_AUX_REVERBHI* reverb, f32* contents) {
    u32 i;
    for (i = 0; i < sizeof(lines[0]) / sizeof(f32); i++) {
        contents[i] *= 0x1p-130f;
    }
    for (i = 0; i < 18; i++) {
        reverb->rv.AP[i].lastOutput *= 0x1p-130f;
    }
}

void test_reverb(void) {
    static SND_AUX_REVERBHI fast, plain;
    static s32 samples[3][160], expected[3][160];
    void* (*hook)(u32) = salHooks.malloc;
    u32 round, block, channel, i;
    salHooks.malloc = take_line;
    check_seed = 5;
    port_be_careful(FALSE);
    for (round = 0; round < 3; round++) {
        // The game has a delay before everything else. Two of these points make no sense.
        f32 before = round == 0 ? 0.1f : 0.0f;
        u32 different = 0;
        freeLine = lines[0];
        CHECK(ReverbHICreate(&fast.rv, round ? 0.6f : 1.0f, 2.0f, 0.8f, 0.5f, before, 0.0f));
        CHECK(freeLine <= lines[1]);
        freeLine = lines[1];
        CHECK(ReverbHICreate(&plain.rv, round ? 0.6f : 1.0f, 2.0f, 0.8f, 0.5f, before, 0.0f));
        if (round == 2) {
            fast.rv.C[1].outPoint = plain.rv.C[1].outPoint = 0;
            fast.rv.AP[5].outPoint = plain.rv.AP[5].outPoint = 20;
        }
        for (block = 0; block < 70; block++) {
            // From silence to more than fits into the result. After a while, only traces are left.
            f32 loudest = block % 10 == 9 || block >= 50 ? 0.0f : block == 25 ? 3e9f : 20000.0f;
            if (block == 50) {
                fade_out(&fast, lines[0]);
                fade_out(&plain, lines[1]);
            }
            for (i = 0; i < 480; i++) {
                expected[0][i] = samples[0][i] = (s32)next_float(-loudest, loudest);
            }
            ReverbHICallback(samples[0], samples[1], samples[2], &fast);
            for (channel = 0; channel < 3; channel++) {
                plain_reverb(expected[channel], &plain, channel);
            }
            different += memcmp(samples, expected, sizeof(samples)) != 0;
            different += reverb_differences(&fast, &plain);
        }
        for (channel = 0; before != 0.0f && channel < 3; channel++) {
            f32 **a = (f32**)(fast.rv.preDelayLine[channel] + 0x6E), **b = (f32**)(plain.rv.preDelayLine[channel] + 0x6E);
            CHECK(*b - *a == lines[1] - lines[0]);
            *a = *b = NULL;
        }
        CHECK(memcmp(lines[0], lines[1], sizeof(lines[0])) == 0);
        CHECK(different == 0);
    }
    salHooks.malloc = hook;
}
