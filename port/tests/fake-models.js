// Made-up models for the made-up disc: boxes and planes in the formats of the game's 3D library
// (include/C3). Offsets inside these files become pointers when the game loads them.
import { Data, align } from './fake-data.js';

// A file that is written piece by piece. Every piece knows its offset.
class File {
  pieces = [];
  size = 0;
  add(size, alignment = 4) {
    const at = align(this.size, alignment);
    const data = new Data(size);
    this.pieces.push([at, data.bytes]);
    this.size = at + size;
    return { at, data };
  }
  finish() {
    const bytes = new Uint8Array(align(this.size, 32));
    for (const [at, piece] of this.pieces) {
      bytes.set(piece, at);
    }
    return bytes;
  }
}

// ---- Shapes ----
// { points: [[x, y, z]], normals, uvs, triangles: [corner numbers] }

// The game's world is upside down: heights are negative. The functions here take positive ones.
const turned = ([x, y, z]) => [x, -y, z];

// A flat grid. `place(u, v)` gives the position, with u and v from 0 to 1.
function grid(across, along, normal, place, repeat = 1) {
  const shape = { points: [], normals: [], uvs: [], triangles: [] };
  for (let j = 0; j <= along; j++) {
    for (let i = 0; i <= across; i++) {
      shape.points.push(turned(place(i / across, j / along)));
      shape.normals.push(turned(normal));
      shape.uvs.push([i / across * repeat, j / along * repeat]);
    }
  }
  for (let j = 0; j < along; j++) {
    for (let i = 0; i < across; i++) {
      const corner = j * (across + 1) + i;
      shape.triangles.push(corner + 1, corner, corner + across + 1, corner + 1, corner + across + 1, corner + across + 2);
    }
  }
  return shape;
}

export function merge(...shapes) {
  const all = { points: [], normals: [], uvs: [], triangles: [] };
  for (const shape of shapes) {
    const first = all.points.length;
    for (const list of ['points', 'normals', 'uvs']) {
      all[list].push(...shape[list]);
    }
    all.triangles.push(...shape.triangles.map((corner) => corner + first));
  }
  return all;
}

// Level ground around (x, z).
export const plane = (x, y, z, width, depth, steps = 1, repeat = 1) =>
  grid(steps, steps, [0, 1, 0], (u, v) => [x + (u - 0.5) * width, y, z + (v - 0.5) * depth], repeat);

// A box around (x, y, z), with every side divided `steps` times.
export function box(x, y, z, width, height, depth, steps = 1) {
  const sides = [];
  for (const axis of [0, 1, 2]) {
    for (const side of [-1, 1]) {
      const normal = [0, 0, 0], size = [width, height, depth], [a, b] = [[1, 2], [2, 0], [0, 1]][axis];
      normal[axis] = side;
      sides.push(grid(steps, steps, normal, (u, v) => {
        const point = [x, y, z];
        point[axis] += side * size[axis] / 2;
        point[a] += (side < 0 ? u - 0.5 : 0.5 - u) * size[a];
        point[b] += (v - 0.5) * size[b];
        return point;
      }));
    }
  }
  return merge(...sides);
}

// ---- Geometry, see fn_800BCEF8 ----

const S16 = 3, F32 = 4, RGBA8 = 5;
const INDEX8 = 2, INDEX16 = 3;

// `objects` are { shape, texture, color?, shift?, skinned? }. Positions are 16-bit numbers with
// `shift` bits after the point. A skinned object keeps positions and normals side by side.
export function geometry(objects) {
  const file = new File(), header = file.add(0x14), list = file.add(objects.length * 8);
  header.data.u32(0, 1, 0, 0, objects.length, list.at);
  objects.forEach(({ shape, texture = 0, color, shift = 8, skinned = false }, number) => {
    const layout = file.add(0x34, 32), at = (piece) => piece.at - layout.at;
    list.data.u32(number * 8, layout.at, 0);
    const count = shape.points.length, scale = 2 ** shift;
    const positions = file.add(8), normals = file.add(12), textures = file.add(16), display = file.add(12);
    const points = file.add(count * (skinned ? 12 : 6), 32);
    shape.points.forEach((point, i) => points.data.s16(i * (skinned ? 12 : 6), ...point.map((value) => Math.round(value * scale))));
    positions.data.u32(0, at(points)).u16(4, count).u8(6, S16 << 4 | shift, skinned ? 6 : 3);
    if (skinned) {
      shape.normals.forEach((normal, i) => points.data.s16(i * 12 + 6, ...normal.map((value) => Math.round(value * scale))));
      normals.data.u32(0, at(points) + 6).u16(4, count).u8(6, S16 << 4 | shift, 6).f32(8, 50);
    } else {
      const values = file.add(count * 6, 32);
      shape.normals.forEach((normal, i) => values.data.s16(i * 6, ...normal.map((value) => Math.round(value * 0x4000))));
      normals.data.u32(0, at(values)).u16(4, count).u8(6, S16 << 4 | 14, 3).f32(8, 50);
    }
    const uvs = file.add(count * 4, 32);
    shape.uvs.forEach((uv, i) => uvs.data.s16(i * 4, ...uv.map((value) => Math.round(value * 1024))));
    textures.data.u32(0, at(uvs)).u16(4, count).u8(6, S16 << 4 | 10, 2);
    let colors;
    if (color !== undefined) {
      colors = file.add(12);
      colors.data.u32(0, at(colors) + 8).u16(4, 1).u8(6, RGBA8 << 4, 4).u32(8, color);
    }

    // Triangles with an index for the position, the normal and the place on the texture.
    const wide = count > 256, each = wide ? 6 : 3, corners = shape.triangles.length;
    const primitives = file.add(align(3 + corners * each, 32), 32);
    primitives.data.u8(0, 0x90).u16(1, corners);
    shape.triangles.forEach((corner, i) => primitives.data[wide ? 'u16' : 'u8'](3 + i * each, corner, corner, corner));
    const type = wide ? INDEX16 : INDEX8, states = file.add(3 * 16);
    // The game expects the first and the last one at these places.
    states.data.u8(0, 1).u32(4, texture | 0x110000); // repeats
    states.data.u8(16, 2).u32(20, type << 2 | type << 4 | type << 10, at(primitives), primitives.data.bytes.length);
    states.data.u8(32, 3).u32(36, 1); // the texture times the light
    display.data.u32(0, at(primitives), at(states)).u16(8, 3);

    layout.data.u32(0, at(positions), colors ? at(colors) : 0, at(textures), at(normals), at(display)).u8(0x14, 1);
    [0, 1, 2].forEach((axis) => {
      const values = shape.points.map((point) => point[axis]);
      layout.data.f32(0x1C + axis * 8, Math.min(...values), Math.max(...values));
    });
  });
  return file.finish();
}

// ---- Bones, see LoadActorLayout ----

// The game shows left-handed players with mirrored animations, see fn_800B313C. This needs bones with
// their z axis up and their y axis to the side. This is how the first bone is turned for that.
const PLAYER_AXES = [-0.5, -0.5, -0.5, 0.5];

// `bones` are { parent?, at?: [x, y, z], object?, id? }, with every bone's children right behind it.
// Places are relative to the parent. `skinned` is the number of the object that all of them move.
export function skeleton(bones, skinned = 0xFFFF, { player = false } = {}) {
  const file = new File(), header = file.add(0x20), list = file.add(bones.length * 0x1C);
  const place = (i) => (i === undefined || i < 0 ? 0 : list.at + i * 0x1C);
  header.data.u32(0, 1).u16(4, 0, bones.length).u32(8, 4, list.at).u16(0x14, skinned);
  bones.forEach(({ parent, at = [0, 0, 0], object = 0xFFFF, id }, i) => {
    const control = file.add(0x44);
    const [x, y, z] = turned(at), isRoot = parent === undefined;
    control.data.u8(0, 1 | 4 | 8).f32(4, 1, 1, 1, ...(player && isRoot ? PLAYER_AXES : [0, 0, 0, 1]), ...(player && !isRoot ? [z, x, y] : [x, y, z])); // scale, rotation, position
    const siblings = bones.map((_, k) => k).filter((k) => bones[k].parent === parent), order = siblings.indexOf(i);
    list.data.u32(i * 0x1C, control.at, place(siblings[order - 1]), place(siblings[order + 1]), place(parent),
      place(bones.findIndex((bone) => bone.parent === i)));
    list.data.u16(i * 0x1C + 0x14, object, id ?? i).u8(i * 0x1C + 0x18, 1, 0);
  });
  return file.finish();
}

// ---- Skins, see SKNLoadFile and fn_800BF2A8 ----

// The parts of a skinned object in the order of its points, as { shape, bones: [number, …] }: points
// that follow one bone come first, then those between two bones, then those between more.
export function skin(parts, shift = 8) {
  const file = new File(), header = file.add(0x24), scale = 2 ** shift;
  const single = parts.filter(({ bones }) => bones.length === 1), pairs = parts.filter(({ bones }) => bones.length === 2);
  const others = parts.filter(({ bones }) => bones.length > 2);
  const lists = [[single, 0x40, 0], [pairs, 0x74, 2], [others, 0x44, 4]].map(([own, size, at], kind) => {
    const count = own.reduce((sum, { bones }) => sum + (kind === 2 ? bones.length : 1), 0), list = file.add(count * size);
    header.data.u16(at, count).u32(8 + kind * 4, count ? list.at : 0);
    return list;
  });
  header.data.u8(6, shift);
  let target = 0, added = 0;
  const vertices = (shape) => {
    const points = file.add(shape.points.length * 12, 32);
    shape.points.forEach((point, i) => points.data.s16(i * 12, ...[...point, ...shape.normals[i]].map((value) => Math.round(value * scale))));
    return points.at;
  };
  [...single, ...pairs, ...others].forEach(({ shape, bones }, i) => {
    const count = shape.points.length, from = vertices(shape), to = target;
    target += align(count * 12, 32);
    if (bones.length === 1) {
      lists[0].data.u32(i * 0x40 + 0x30, from, to).u16(i * 0x40 + 0x38, bones[0], count);
    } else if (bones.length === 2) {
      const at = (i - single.length) * 0x74, weights = file.add(count * 2, 32);
      for (let point = 0; point < count; point++) {
        weights.data.u8(point * 2, 64 + point % 3 * 64, 192 - point % 3 * 64);
      }
      lists[1].data.u32(at + 0x60, from, weights.at, to).u16(at + 0x6C, ...bones, count);
    } else {
      bones.forEach((bone, k) => {
        const at = added++ * 0x44, weights = file.add(count, 32), indices = file.add(count * 2, 32);
        weights.data.bytes.fill(Math.floor(256 / bones.length) + (k < 256 % bones.length ? 1 : 0));
        indices.data.u16(0, ...Array.from({ length: count }, (_, point) => point));
        lists[2].data.u32(at + 0x30, from, indices.at, to, weights.at).u16(at + 0x40, bone, count);
      });
      header.data.u32(0x14, to, count * 12); // is cleared first
    }
  });
  return file.finish();
}

// ---- Animations, see ANIMGet ----

// Animations that turn each of the bones back and forth. The game asks for them by number, and
// different numbers share the same ones here. `bones` are the numbers that skeleton calls `id`. The
// first ones hardly move, because the game expects that players stand, with their hands above the ground.
export function animations(count, bones, { different = 3, keys = 5, player = false } = {}) {
  const file = new File(), tracks = different * bones.length;
  const header = file.add(0x18), sequences = file.add(count * 0xC), list = file.add(tracks * 0x10);
  const frames = file.add(tracks * keys * 0xC), settings = file.add(tracks * keys * 8, 32), name = file.add(4);
  header.data.u32(0, 1, sequences.at).u16(8, 0, count, tracks, tracks * keys);
  for (let i = 0; i < count; i++) {
    sequences.data.u32(i * 0xC, name.at, list.at + i % different * bones.length * 0x10).u16(i * 0xC + 8, bones.length);
  }
  for (let track = 0; track < tracks; track++) {
    const i = track % bones.length, sequence = Math.floor(track / bones.length), length = 40 + sequence * 20;
    list.data.f32(track * 0x10, length).u32(track * 0x10 + 4, frames.at + track * keys * 0xC);
    list.data.u16(track * 0x10 + 8, keys, bones[i]).u8(track * 0x10 + 0xC, S16 << 4 | 14, 8, 6 << 4, 1); // rotation, slerp, in place of the pose at rest
    for (let key = 0; key < keys; key++) {
      const at = track * keys + key, turn = [0, 0, 0];
      const angle = key % 2 * (key % 4 === 1 ? 1 : -1) * (0.1 + (i + sequence) % 5 * 0.05) * (i < 4 ? 0.1 : 1);
      turn[(i + sequence) % 3] = Math.sin(angle);
      const [x, y, z, w] = [...turn, Math.cos(angle)], [a, b, c, d] = player && i === 0 ? PLAYER_AXES : [0, 0, 0, 1];
      const rotation = [d * x + a * w + b * z - c * y, d * y - a * z + b * w + c * x, d * z + a * y - b * x + c * w, d * w - a * x - b * y - c * z];
      frames.data.f32(at * 0xC, length * key / (keys - 1)).u32(at * 0xC + 4, settings.at + at * 8, settings.at + at * 8);
      settings.data.s16(at * 8, ...rotation.map((value) => Math.round(value * 0x3FFF)));
    }
  }
  return file.finish();
}

// ---- What a ball bounces off, see didCollideWithBoundingBoxes ----

// `groups` are { shape, type }. Each has a box around it and a list of separate triangles, which
// ends with one that is empty. A ball only bounces off the side from which the corners of a triangle
// run counterclockwise. In what is drawn they run clockwise.
export function collision(groups) {
  const file = new File(), header = file.add(4 + (groups.length + 1) * 4), boxes = file.add(groups.length * 0x18);
  header.data.u16(0, groups.length).u32(4, boxes.at);
  groups.forEach(({ shape, type }, i) => {
    const corners = shape.triangles.map((_, k, all) => shape.points[all[k + 2 - k % 3 * 2]]), group = file.add(4 + corners.length * 0x10 + 4);
    header.data.u32(8 + i * 4, group.at);
    group.data.u16(2, corners.length / 3);
    corners.forEach((corner, k) => group.data.f32(4 + k * 0x10, ...corner).u16(0x10 + k * 0x10, type));
    boxes.data.f32(i * 0x18, ...[Math.min, Math.max].flatMap((end) => [0, 1, 2].map((axis) =>
      end(...corners.map((corner) => corner[axis])) + (end === Math.min ? -1 : 1))));
  });
  return file.finish();
}
