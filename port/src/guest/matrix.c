// The SDK's vector, matrix and quaternion math. The originals in src/Dolphin/mtx are written
// in PowerPC paired-single assembly. These versions read every input before they write a
// result, because the game often passes the same object for both. They add up in the
// originals' order, so that only the console's fused multiply-add and its estimated roots
// and reciprocals can lead to another last digit.
#include "Dolphin/mtx.h"
#include "Dolphin/mtxext.h"
#include "math.h"

// Four floats that need no alignment. A matrix row fits one.
typedef f32 Row __attribute__((vector_size(16), aligned(4)));
typedef s32 Bits __attribute__((vector_size(16), aligned(4)));

static inline Row load_row(const f32* row) { return *(const Row*)row; }
static inline void store_row(f32* row, Row value) { *(Row*)row = value; }

void PSVECAdd(const Vec* a, const Vec* b, Vec* out) {
    Vec sum = {a->x + b->x, a->y + b->y, a->z + b->z};
    *out = sum;
}

void PSVECSubtract(const Vec* a, const Vec* b, Vec* out) {
    Vec difference = {a->x - b->x, a->y - b->y, a->z - b->z};
    *out = difference;
}

void PSVECScale(const Vec* a, f32 scale, Vec* out) {
    Vec scaled = {a->x * scale, a->y * scale, a->z * scale};
    *out = scaled;
}

f32 PSVECDotProduct(const Vec* a, const Vec* b) { return a->x * b->x + a->y * b->y + a->z * b->z; }

void PSVECCrossProduct(const Vec* a, const Vec* b, Vec* out) {
    Vec cross = {a->y * b->z - a->z * b->y, a->z * b->x - a->x * b->z, a->x * b->y - a->y * b->x};
    *out = cross;
}

// 1 / sqrt(square). The console refined an estimate with this formula. The root here is already
// exact, but zero, infinity and the smallest numbers give NaN or -infinity only this way.
static f32 inverse_root(f32 square) {
    f32 inverse = 1.0f / __builtin_elementwise_sqrt(square);
    return (3.0f - inverse * inverse * square) * (inverse * 0.5f);
}

static f32 root(f32 square) { return square == 0.0f ? square : square * inverse_root(square); }

static f32 square_length(const Vec* a) { return a->z * a->z + a->x * a->x + a->y * a->y; }

void PSVECNormalize(const Vec* a, Vec* out) { PSVECScale(a, inverse_root(square_length(a)), out); }

f32 PSVECMag(const Vec* a) { return root(square_length(a)); }

f32 PSVECSquareDistance(const Vec* a, const Vec* b) {
    Vec difference;
    PSVECSubtract(a, b, &difference);
    return PSVECDotProduct(&difference, &difference);
}

f32 PSVECDistance(const Vec* a, const Vec* b) { return root(PSVECSquareDistance(a, b)); }

static void set_rows(Mtx m, f32 m00, f32 m01, f32 m02, f32 m03, f32 m10, f32 m11, f32 m12, f32 m13, f32 m20, f32 m21,
                     f32 m22, f32 m23) {
    store_row(m[0], (Row){m00, m01, m02, m03});
    store_row(m[1], (Row){m10, m11, m12, m13});
    store_row(m[2], (Row){m20, m21, m22, m23});
}

void PSMTXIdentity(Mtx m) { PSMTXScale(m, 1.0f, 1.0f, 1.0f); }

void PSMTXCopy(const Mtx from, Mtx to) {
    Row row0 = load_row(from[0]), row1 = load_row(from[1]), row2 = load_row(from[2]);
    store_row(to[0], row0);
    store_row(to[1], row1);
    store_row(to[2], row2);
}

void PSMTXConcat(const Mtx a, const Mtx b, Mtx out) {
    // An infinite translation doesn't reach the first two columns.
    const Row translation = {0.0f, 0.0f, 0.0f, 1.0f};
    const Bits reached = {0, 0, -1, -1};
    Row row0 = load_row(b[0]), row1 = load_row(b[1]), row2 = load_row(b[2]);
    Row result[3];
    int i;
    for (i = 0; i < 3; i++) {
        result[i] = a[i][0] * row0 + a[i][1] * row1 + a[i][2] * row2 + (Row)((Bits)(a[i][3] * translation) & reached);
    }
    store_row(out[0], result[0]);
    store_row(out[1], result[1]);
    store_row(out[2], result[2]);
}

void PSMTXTranspose(const Mtx a, Mtx out) {
    set_rows(out, a[0][0], a[1][0], a[2][0], 0.0f, a[0][1], a[1][1], a[2][1], 0.0f, a[0][2], a[1][2], a[2][2], 0.0f);
}

u32 PSMTXInverse(const Mtx a, Mtx out) {
    f32 m00 = a[0][0], m01 = a[0][1], m02 = a[0][2], m03 = a[0][3];
    f32 m10 = a[1][0], m11 = a[1][1], m12 = a[1][2], m13 = a[1][3];
    f32 m20 = a[2][0], m21 = a[2][1], m22 = a[2][2], m23 = a[2][3];
    f32 c00 = m11 * m22 - m12 * m21, c01 = m02 * m21 - m01 * m22, c02 = m01 * m12 - m02 * m11;
    f32 determinant = m00 * c00 + m10 * c01 + m20 * c02;
    f32 scale;

    if (determinant == 0.0f) {
        return 0;
    }
    // The console refines an estimate this way, which overflows for the smallest determinants.
    scale = 1.0f / determinant;
    scale = scale + scale - determinant * (scale * scale);
    {
        f32 i00 = c00 * scale, i01 = c01 * scale, i02 = c02 * scale;
        f32 i10 = (m12 * m20 - m10 * m22) * scale, i11 = (m00 * m22 - m02 * m20) * scale;
        f32 i12 = (m02 * m10 - m00 * m12) * scale, i20 = (m10 * m21 - m11 * m20) * scale;
        f32 i21 = (m01 * m20 - m00 * m21) * scale, i22 = (m00 * m11 - m01 * m10) * scale;
        set_rows(out, i00, i01, i02, -(i00 * m03 + i01 * m13 + i02 * m23), i10, i11, i12,
                 -(i10 * m03 + i11 * m13 + i12 * m23), i20, i21, i22, -(i20 * m03 + i21 * m13 + i22 * m23));
    }
    return 1;
}

void PSMTXTrans(Mtx m, f32 x, f32 y, f32 z) {
    set_rows(m, 1.0f, 0.0f, 0.0f, x, 0.0f, 1.0f, 0.0f, y, 0.0f, 0.0f, 1.0f, z);
}

void PSMTXTransApply(const Mtx a, Mtx out, f32 x, f32 y, f32 z) {
    if (a != out) {
        PSMTXCopy(a, out);
    }
    out[0][3] += x;
    out[1][3] += y;
    out[2][3] += z;
}

void PSMTXScale(Mtx m, f32 x, f32 y, f32 z) {
    set_rows(m, x, 0.0f, 0.0f, 0.0f, 0.0f, y, 0.0f, 0.0f, 0.0f, 0.0f, z, 0.0f);
}

void PSMTXScaleApply(const Mtx a, Mtx out, f32 x, f32 y, f32 z) {
    Row row0 = load_row(a[0]) * x, row1 = load_row(a[1]) * y, row2 = load_row(a[2]) * z;
    store_row(out[0], row0);
    store_row(out[1], row1);
    store_row(out[2], row2);
}

void PSMTXRotTrig(Mtx m, char axis, f32 s, f32 c) {
    switch (axis | 0x20) {
        case 'x':
            set_rows(m, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, c, -s, 0.0f, 0.0f, s, c, 0.0f);
            break;
        case 'y':
            set_rows(m, c, 0.0f, s, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, -s, 0.0f, c, 0.0f);
            break;
        case 'z':
            set_rows(m, c, -s, 0.0f, 0.0f, s, c, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
            break;
    }
}

void PSMTXRotAxisRad(Mtx m, const Vec* axis, f32 angle) {
    f32 s = sinf(angle), c = cosf(angle), t = 1.0f - c;
    Vec v;
    f32 tx, ty, tz;
    PSVECNormalize(axis, &v);
    tx = t * v.x;
    ty = t * v.y;
    tz = t * v.z;
    set_rows(m, tx * v.x + c, tx * v.y - s * v.z, tx * v.z + s * v.y, 0.0f, tx * v.y + s * v.z, ty * v.y + c,
             ty * v.z - s * v.x, 0.0f, tx * v.z - s * v.y, ty * v.z + s * v.x, tz * v.z + c, 0.0f);
}

void PSMTXQuat(Mtx m, const Quaternion* q) {
    f32 x = q->x, y = q->y, z = q->z, w = q->w;
    f32 xx = x * x, yy = y * y, zz = z * z, zw = z * w, yw = y * w, xw = x * w;
    f32 xy = x * y, xz_yw = x * z + yw, yz_xw = y * z + xw;
    f32 square = zz + xx + (w * w + yy), scale = 1.0f / square;
    scale = scale * (2.0f - square * scale) * 2.0f; // NaN for zero and infinity, like the console
    set_rows(m, 1.0f - (zz + yy) * scale, (xy - zw) * scale, xz_yw * scale, 0.0f, (xy + zw) * scale,
             1.0f - (zz + xx) * scale, (yz_xw - xw * 2.0f) * scale, 0.0f, (xz_yw - yw * 2.0f) * scale, yz_xw * scale,
             1.0f - (xx + yy) * scale, 0.0f);
}

static f32 multiply_row(const f32* row, f32 x, f32 y, f32 z) {
    return row[2] * z + row[0] * x + (row[3] + row[1] * y);
}

void PSMTXMultVec(const Mtx m, const Vec* v, Vec* out) {
    f32 x = v->x, y = v->y, z = v->z;
    Vec result = {multiply_row(m[0], x, y, z), multiply_row(m[1], x, y, z), multiply_row(m[2], x, y, z)};
    *out = result;
}

void PSMTXMultVecArray(const Mtx m, const Vec* v, Vec* out, u32 count) {
    for (; count != 0; count--, v++, out++) {
        f32 x = v->x, y = v->y, z = v->z;
        Vec result = {
            m[0][0] * x + m[0][3] + m[0][1] * y + m[0][2] * z,
            m[1][0] * x + m[1][3] + m[1][1] * y + m[1][2] * z,
            multiply_row(m[2], x, y, z),
        };
        *out = result;
    }
}

void PSMTXMultVecSR(const Mtx m, const Vec* v, Vec* out) {
    f32 x = v->x, y = v->y, z = v->z;
    Vec result = {
        m[0][0] * x + m[0][1] * y + m[0][2] * z,
        m[1][0] * x + m[1][1] * y + m[1][2] * z,
        m[2][0] * x + m[2][1] * y + m[2][2] * z,
    };
    *out = result;
}

// The count is declared as a pointer in the SDK headers.
void PSMTXMultVecArraySR(const Mtx m, f32* v, f32* out, f32* count) {
    u32 i;
    for (i = 0; i < (u32)count; i++) {
        f32 x = v[i * 3], y = v[i * 3 + 1], z = v[i * 3 + 2];
        Vec result = {
            m[0][0] * x + m[0][1] * y + m[0][2] * z,
            m[1][0] * x + m[1][1] * y + m[1][2] * z,
            m[2][2] * z + m[2][0] * x + m[2][1] * y,
        };
        ((Vec*)out)[i] = result;
    }
}

// Store a 3x4 matrix by columns.
void PSMTXReorder(const Mtx34 a, Mtx43 out) {
    int row, column;
    for (column = 0; column < 4; column++) {
        for (row = 0; row < 3; row++) {
            out[column][row] = a[row][column];
        }
    }
}

void PSMTX44Identity(Mtx44 m) {
    PSMTXIdentity(m);
    store_row(m[3], (Row){0.0f, 0.0f, 0.0f, 1.0f});
}

void PSMTX44Copy(const Mtx44 from, Mtx44 to) {
    Row last = load_row(from[3]);
    PSMTXCopy(from, to);
    store_row(to[3], last);
}

void PSMTX44Concat(const Mtx44 a, const Mtx44 b, Mtx44 out) {
    Row row0 = load_row(b[0]), row1 = load_row(b[1]), row2 = load_row(b[2]), row3 = load_row(b[3]);
    Row result[4];
    int i;
    for (i = 0; i < 4; i++) {
        result[i] = a[i][0] * row0 + a[i][1] * row1 + a[i][2] * row2 + a[i][3] * row3;
    }
    for (i = 0; i < 4; i++) {
        store_row(out[i], result[i]);
    }
}

void PSMTX44RotTrig(Mtx44 m, char axis, f32 s, f32 c) {
    if ((axis | 0x20) >= 'x' && (axis | 0x20) <= 'z') {
        PSMTXRotTrig(m, axis, s, c);
        store_row(m[3], (Row){0.0f, 0.0f, 0.0f, 1.0f});
    }
}

void PSMTX44MultVec(const Mtx44 m, const Vec* v, Vec* out) {
    f32 scale = 1.0f / multiply_row(m[3], v->x, v->y, v->z);
    PSMTXMultVec(m, v, out);
    PSVECScale(out, scale, out);
}

void PSMTX44MultVecArray(const Mtx44 m, const Vec* v, Vec* out, u32 count) {
    while (count-- != 0) {
        PSMTX44MultVec(m, v++, out++);
    }
}

void PSQUATAdd(const Quaternion* a, const Quaternion* b, Quaternion* out) {
    store_row(&out->x, load_row(&a->x) + load_row(&b->x));
}

void PSQUATScale(const Quaternion* a, f32 scale, Quaternion* out) { store_row(&out->x, load_row(&a->x) * scale); }

f32 PSQUATDotProduct(const Quaternion* a, const Quaternion* b) {
    return a->x * b->x + a->z * b->z + (a->y * b->y + a->w * b->w);
}

void PSQUATMultiply(const Quaternion* a, const Quaternion* b, Quaternion* out) {
    Quaternion product = {
        a->y * b->z + a->w * b->x + (a->x * b->w - a->z * b->y),
        a->z * b->x - a->x * b->z + (a->y * b->w + a->w * b->y),
        a->w * b->z - a->y * b->x + (a->z * b->w + a->x * b->y),
        a->w * b->w - a->y * b->y - (a->z * b->z + a->x * b->x),
    };
    *out = product;
}

void PSQUATNormalize(const Quaternion* a, Quaternion* out) {
    f32 square = PSQUATDotProduct(a, a);
    PSQUATScale(a, square >= 0.00001f ? inverse_root(square) : 0.0f, out);
}
