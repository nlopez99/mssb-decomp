// What a match loads, made up: stadiums, players, and what they share. The files have the
// structure that the game expects, with boxes and planes in place of the real models.
import { Data, bundle, pack } from './fake-data.js';
import { animations, box, collision, geometry, merge, plane, skeleton, skin } from './fake-models.js';
import { compressed, sprites, textureFile, tiles } from './fake-pictures.js';

const GRASS = 1, WALL = 2, FOUL_LINE = 4, DIRT = 6;

// A model is its bones and its geometry. This one is a box on each of its bones. With `colored`, each
// box has a color of its own, which the game can change.
const boxModel = (size, texture = 0, count = 1, colored = false) => [
  skeleton(Array.from({ length: count }, (_, i) => ({ object: colored ? i : 0, parent: i ? 0 : undefined, at: [0, i ? size : 0, 0] }))),
  geometry(Array.from({ length: colored ? count : 1 }, (_, i) => (
    { shape: box(0, 0, 0, size, size, size), texture, ...(colored && { color: 0xC0C0C0FF - i * 0x10101000 }) }))),
];

// ---- Animated textures, see fn_80025DDC and fn_80025FFC ----

// Nothing is animated, and all lists say so.
const textureAnimation = () => new Data(0x20).bytes;
function textureStates() {
  const SETS = 10, data = new Data(0x10 + SETS * 4 + 0x20);
  data.u32(0, 0, 0x10, 0x10, SETS).u32(0x10, ...new Array(SETS).fill(0x10 + SETS * 4));
  data.bytes.fill(0xFF, 0x10 + SETS * 4); // no clip
  return data.bytes;
}

// ---- Stadiums, see StadiumFile and fn_3_5EC0 ----

// `more` objects stand around the field.
function stadium(more = 0) {
  // Home plate is at the origin, and z points to the outfield.
  const lawn = plane(0, 0, 50, 260, 260, 32, 32), infield = plane(0, 0.02, 20, 36, 36, 12, 8);
  const walls = [box(0, 3, 120, 200, 6, 1, 6), box(-100, 3, 50, 1, 6, 140, 6), box(100, 3, 50, 1, 6, 140, 6), box(0, 3, -25, 200, 6, 1, 6)];
  const stands = [-1, 1].map((side) => merge(...Array.from({ length: 10 }, (_, i) => box(side * (104 + i * 2), 1 + i, 50, 2, 2 + i, 140, 4))));
  const objects = [
    { shape: lawn, texture: 6, shift: 7 }, { shape: infield, texture: 7 }, { shape: merge(...walls), texture: 8, shift: 7 },
    ...stands.map((shape, i) => ({ shape, texture: 9 + i, shift: 7 })),
    ...Array.from({ length: more }, (_, i) => ({ shape: box((i % 40 - 19.5) * 5, 3, 105 - Math.floor(i / 40) * 5, 2, 6, 2, 4), texture: i % 6 + 6, shift: 7 })),
  ];
  const sky = geometry([{ shape: box(0, 50, 50, 500, 300, 500), texture: 11, shift: 5 }]);
  // The shadows of the stadium are drawn into one of these pictures, which has to be large.
  const shadows = { width: 512, height: 480, format: 0, bytes: new Uint8Array(512 * 480 / 2) };
  const small = tiles(12, 64, 64), pictures = Array.from({ length: 0x1DC }, (_, i) => small[i] ?? small[i % 12]);
  for (const i of [0x49, 0x95, 0x1DB, 0x121, 0x1B2, 0xFB]) {
    pictures[i] = shadows;
  }
  // The spectators' pictures are put together from parts of others.
  for (let i = 0; i < 6; i++) {
    pictures[i] = compressed(256, 256, (x, y) => (x >> 1 ^ y >> 1) * 0x1357 + i * 0x2222 & 0xFFFF);
  }
  const ground = collision([
    { shape: plane(0, 0, 50, 260, 260, 2), type: GRASS }, { shape: plane(0, 0.01, 20, 36, 36), type: DIRT },
    ...walls.map((shape) => ({ shape, type: WALL })), { shape: plane(0, 0.01, 60, 0.2, 120), type: FOUL_LINE },
  ]);
  return bundle(
    skeleton(objects.map((_, i) => ({ object: i }))), skeleton([{ object: 0 }]), ground, geometry(objects), sky,
    textureFile(pictures), null, null, null, null, textureFile(tiles(16, 32, 32)), null, null,
  );
}

// The moving things of each stadium, as a list of kinds of files. See fn_3_B9D68 and its callers.
const EXTRAS = [
  [1, 2, 4, 4, 4, 4, 2, 8, 9],
  [1, 2, 2, 2, 2, 2, 2, 6, 6, 6, 8, 9, 8, 9, 0, 0],
  [1, 2, 2, 4, 2, 2, 2, 2, 4, 2, 2, 2, 2, 6, 6, 8, 8, 9, 8, 9, 8, 8, 8, 9, 0, 0],
  [1, 3, 4, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7],
  [1, 2, 4, 2, 2, 2, 2, 2, 2, 6, 6, 6, 6, 8, 9, 0, 0],
  [1, 4, 4, 2, 3, 2, 2, 2, 2, 6, 6, 6, 8, 9, 8, 9, 7, 7],
  [1, ...new Array(16).fill(2), ...new Array(7).fill(4), 2, 2, 4, 2, 2, 4, 4, ...new Array(16).fill(6)],
];

// The most bones that the game expects in the simple models of each stadium.
const EXTRA_BONES = [2, 14, 4, 2, 2, 2, 7];
const TOY_FIELD = 6; // changes the colors of its models

const moves = (bones = 4) => animations(32, Array.from({ length: bones }, (_, i) => i), { keys: 3 });

function parts(kinds, bones, colored) {
  let sheets = 0;
  return bundle(...kinds.flatMap((kind) => {
    switch (kind) {
      case 0: return [sheets++ === 0 ? textureFile(tiles(8)) : sprites(24, 8)]; // the pictures, then their animations
      case 1: return [textureFile(tiles(16))];
      case 2: return boxModel(1, 0, bones, colored);
      case 3: { const { bones, shape, skinning } = snake(18); return [bones, shape, skinning]; } // see fn_3_E3B88
      case 4: return [...boxModel(1, 1, 4, colored), moves()];
      case 6: return [collision([{ shape: box(0, 0, 0, 1, 1, 1), type: WALL }])];
      case 7: return [moves()];
      case 8: return [textureAnimation()];
      default: return [textureStates()];
    }
  }));
}

// ---- Players, see fn_80017814 ----

// A skinned model of boxes. `bones` are { parent, at, id, size? }, see skeleton. `steps` divides
// the sides of the boxes.
function creature(bones, texture, steps = 1, player = false) {
  const places = [], pieces = [];
  bones.forEach(({ parent, at, size }, i) => {
    places.push(at.map((value, axis) => value + (parent === undefined ? 0 : places[parent][axis])));
    if (!size) {
      return;
    }
    const [x, y, z] = places[i];
    const chain = [i, parent, bones[parent]?.parent].filter((bone) => bone !== undefined);
    // Most points follow one bone, some are between two, and a few between three.
    pieces.push({ shape: box(x, y, z, ...size, steps), bones: chain.slice(0, i % 13 === 12 ? 3 : i % 3 === 2 ? 2 : 1) });
  });
  pieces.sort((a, b) => a.bones.length - b.bones.length);
  return {
    bones: skeleton(bones, 0, { player }),
    shape: geometry([{ shape: merge(...pieces.map(({ shape }) => shape)), texture, skinned: true }]),
    skinning: skin(pieces),
  };
}

const snake = (count = 6, height = 0) =>
  creature(Array.from({ length: count }, (_, i) => ({ parent: i ? i - 1 : undefined, at: [0, i ? 3 / count : height, 0], size: [0.4, 0.4, 0.4] })), 0);

const limb = (ids, parent, step, size) => ids.map((id, i) => ({ id, parent: i ? ids[i - 1] : parent, at: i ? step : [0, 0, 0], size }));
const PLAYER = (() => {
  const side = (sign, arm, leg, finger) => [
    ...limb(arm, 6, [sign * 0.13, -0.02, 0], [0.12, 0.1, 0.1]), { id: finger, parent: arm[5], at: [sign * 0.1, 0, 0], size: [0.1, 0.1, 0.1] },
    ...limb(leg, 4, [0, -0.2, 0.01], [0.12, 0.2, 0.14]),
  ].map((bone) => (bone.id === arm[0] ? { ...bone, at: [sign * 0.2, 0.1, 0] } : bone.id === leg[0] ? { ...bone, at: [sign * 0.12, -0.1, 0] } : bone));
  const all = [
    { id: 0, at: [0, 0, 0], size: [0.05, 0.05, 0.05] }, { id: 4, parent: 0, at: [0, 0.85, 0], size: [0.35, 0.2, 0.25] },
    { id: 5, parent: 4, at: [0, 0.18, 0], size: [0.32, 0.16, 0.22] }, { id: 6, parent: 5, at: [0, 0.18, 0], size: [0.38, 0.2, 0.25] },
    { id: 7, parent: 6, at: [0, 0.16, 0], size: [0.12, 0.1, 0.12] }, { id: 3, parent: 7, at: [0, 0.2, 0], size: [0.35, 0.35, 0.35] },
    { id: 1, parent: 3, at: [-0.08, 0.05, 0.18], size: [0.06, 0.08, 0.02] }, { id: 2, parent: 3, at: [0.08, 0.05, 0.18], size: [0.06, 0.08, 0.02] },
    ...[8, 9, 10, 11, 12, 13, 14, 15].map((id, i) => ({ id, parent: 3, at: [(i % 4 - 1.5) * 0.08, 0.2 + (i >> 2) * 0.05, 0], size: [0.07, 0.05, 0.3] })),
    ...side(-1, [16, 17, 18, 19, 20, 21], [28, 29, 30, 31], 37), ...side(1, [22, 23, 24, 25, 26, 27], [32, 33, 34, 35], 38),
    { id: 36, parent: 4, at: [0, 0, -0.15], size: [0.1, 0.1, 0.1] },
  ];
  // Every bone is followed by its children, and parents are places in the list.
  const sorted = [], visit = (bone) => {
    sorted.push(bone);
    all.filter(({ parent }) => parent === bone.id).forEach(visit);
  };
  visit(all[0]);
  return sorted.map((bone) => ({ ...bone, parent: bone.parent === undefined ? undefined : sorted.findIndex(({ id }) => id === bone.parent) }));
})();
const PLAYER_BONES = PLAYER.map(({ id }) => id);

// There is a detailed model of every player and a simple one, which has no small parts.
const SMALL = [1, 2, 8, 9, 10, 11, 12, 13, 14, 15, 20, 21, 26, 27, 31, 35, 36, 37, 38];
function player(number, simple, more = [null], { steps = 1, room = 0 } = {}) {
  const all = simple ? PLAYER.map((bone) => (SMALL.includes(bone.id) ? { ...bone, size: undefined } : bone)) : PLAYER;
  const { bones, shape, skinning } = creature(all, number % 4, steps, true);
  const pictures = textureFile(simple || steps > 1 ? tiles(4, 16, 16) : tiles(8, 32, 32)), first = new Uint8Array(Math.max(pictures.length, room));
  first.set(pictures);
  return bundle(first, bones, shape, skinning, ...more);
}

// ---- What all matches share ----

// See fn_8001F8A4: 24 models, their animations, and two animated textures.
const things = () => bundle(
  ...Array.from({ length: 24 }, () => [...boxModel(0.3, 0, 2), textureFile(tiles(8, 16, 16))]).flat(),
  moves(2), textureStates(), textureStates(), textureStates(), textureAnimation(), textureStates(), textureAnimation(), textureStates(),
);

// See fn_3_BF6C0.
const effects = () => bundle(textureFile(tiles(24)), sprites(120, 24), textureFile(tiles(24)), textureFile(tiles(24)), ...boxModel(1), textureFile(tiles(24)));

// See fn_3_BF238: seven models with animations and animated textures.
function moreEffects() {
  const files = new Array(44).fill(null);
  for (const [first, animated, states] of [[0, [4, 5], [6, 7]], [8, [12, 13, 14], [15, 16, 17]], [18, [22], [23]], [24, [28], [29]], [30, [34], [35]], [36, [40, 41], [42, 43]]]) {
    [textureFile(tiles(4, 16, 16)), ...boxModel(1, 0, 2), moves(2)].forEach((file, i) => { files[first + i] = file; });
    animated.forEach((i) => { files[i] = textureAnimation(); });
    states.forEach((i) => { files[i] = textureStates(); });
  }
  return bundle(...files);
}

// ---- Menus with models ----

const models = (count, size) => Array.from({ length: count }, () => [...boxModel(size, 0, 2), textureFile(tiles(4, 16, 16))]).flat();
// See fn_2_8C910 and fn_2_8B2C0.
const toyField = () => bundle(...models(19, 1), ...Array.from({ length: 16 }, () => moves(2)));
const fieldThings = () => bundle(...models(4, 0.5));

// See fn_3_11D3AC: 27 models, one of them with a skin, and what they share.
function signs() {
  const all = Array.from({ length: 27 }, () => [...boxModel(0.3, 0, 24), textureFile(tiles(4, 16, 16))]);
  const { bones, shape, skinning } = snake(24, 3.5); // it throws things with its head, which has to stay above the ground
  all[17] = [bones, shape, textureFile(tiles(4, 16, 16))];
  const pictures = Array.from({ length: 3 }, () => textureFile(tiles(16, 16, 16)));
  return bundle(...all.flat(), textureAnimation(), textureStates(), skinning, moves(6), moves(6), moves(6), ...pictures);
}

// See fn_3_166448.
const practice = () => bundle(...boxModel(0.3, 0, 2), textureFile(tiles(4, 16, 16)), textureAnimation(), textureStates());

// The ways of the camera, see fn_3_104B3C. Each has two channels: a camera, and what it looks at.
// The game knows many by number, and here they are all one of a few.
function cameras() {
  const NUMBERS = 512, FRAMES = 300, SIZE = 0x100, height = (y) => -y;
  const ways = [[[0, 3, -9], [3, 4, -9]], [[-14, 5, 4], [-10, 3, 6]], [[25, 12, 0], [-25, 12, 0]], [[0, 25, 70], [10, 20, 60]]];
  const file = new Data(NUMBERS * 4 + 4 + ways.length * SIZE + 0x8000);
  ways.forEach((keys, way) => {
    const at = (NUMBERS + 1) * 4 + way * SIZE, camera = at + 0x20, target = at + 0xA0;
    file.u16(at + 4, FRAMES, 2).u32(at + 8, 0, camera - at, target - at);
    file.u16(camera, 0xFFFF, 0, keys.length).u8(camera + 6, 2).u32(camera + 8, 1);
    keys.forEach(([x, y, z], i) => file.u16(camera + 0xC + i * 0x30, i * FRAMES)
      .f32(camera + 0x10 + i * 0x30, x, height(y), z, 0, 1, 1, 1, 0, 0.87, 1));
    file.u16(target, 0xFFFF, 0, 1).f32(target + 0x10, 0, height(1), 12, 0, 0, 0, 1, 1, 1);
  });
  for (let i = 0; i < NUMBERS; i++) {
    file.u32(i * 4, (NUMBERS + 1) * 4 + i % ways.length * SIZE);
  }
  return file.bytes;
}

// A hand or what is in it, see SETUP_MODEL_PART. It takes the place of one of the player's bones, and
// its fourth file is stored separately.
const handModel = () => boxModel(0.12, 1, 2);
const hand = () => bundle(...handModel(), textureAnimation(), null);

// The menus show players of their own, each with a few animations, two hands and a face, see fn_2_16F78.
const menuPlayer = (number) => player(number, false, [
  animations(64, PLAYER_BONES, { player: true, different: 1 }), ...handModel(), ...handModel(),
  textureAnimation(), textureAnimation(), textureStates(), textureStates(), textureAnimation(), textureStates(),
]);

const PLAYERS = 54, HANDS = 7, FACES = 29;

// Copies of what players need most often, which the game keeps in auxiliary memory. Unlike other
// files these are packed one by one. `entries` is the game's list of them.
function storage(size, entries, animationsOf) {
  const all = new Uint8Array(size), made = new Map();
  const firstFace = PLAYERS * (1 + HANDS + 1), length = ([, flagAndSize]) => flagAndSize & 0xFFFFFFF;
  // Some players only differ in their pictures, which are at the end of the list of players. They
  // replace those of another player, see fn_8002204C.
  const room = Math.max(...entries.slice(33, PLAYERS).map(length));
  const once = (name, make) => made.get(name) ?? made.set(name, make()).get(name);
  const character = (i, simple) => once(`player ${i % 4} ${simple}`, () => player(i, simple, [textureAnimation()], { room }));
  entries.forEach((entry, i) => {
    const [constants, , offset] = entry, size = length(entry), hands = i - PLAYERS;
    const file = i < 33 ? [character(i, false), character(i, true)].find((file) => file.length <= size)
      : i < PLAYERS ? once('pictures', () => textureFile(tiles(4, 32, 32)))
        : hands < PLAYERS * HANDS ? (hands % HANDS < 4 ? once('hand', hand) : once('states', textureStates))
          : i < firstFace ? once(`animations ${size}`, () => animationsOf(size)) : once('states', textureStates);
    if (file.length <= size) { // some hands are never used, and have no room for a model
      const padded = new Uint8Array(size);
      padded.set(file);
      all.set(pack(padded, constants), offset);
    }
  });
  return all;
}

// ---- What the characters can do, and who plays where: see TeamSetup ----

const ABILITIES = 0x06CF8800;

function abilities() {
  const CHARACTERS = 54, SIZE = 0xA0, TEAMS = 12, LINEUPS = 4, data = new Data(TEAMS * (9 * SIZE + LINEUPS * 18));
  for (let i = 0; i < TEAMS * 9; i++) {
    const id = i % CHARACTERS, at = i * SIZE;
    data.u8(at, 120 + id % 5 * 5, 150 + id % 5 * 5, 50, 50, 50).s16(at + 0x24, id).u8(at + 0x26, id & 1, id >> 1 & 1);
    data.u8(at + 0x28, 50, 50, 40 + id % 7 * 5, 50 + id % 7 * 5, 50, 0, 0, 40 + id % 4 * 10, 50, id % 4, 2);
    data.u8(at + 0x37, 5, 5, 5, 5, ...new Array(CHARACTERS).fill(50));
  }
  for (let team = 0; team < TEAMS; team++) {
    for (let lineup = 0; lineup < LINEUPS; lineup++) {
      const players = Array.from({ length: 9 }, (_, i) => (team * 4 + lineup * 9 + i) % CHARACTERS);
      data.u8(TEAMS * 9 * SIZE + (team * LINEUPS + lineup) * 18, ...players, 0, 1, 2, 3, 4, 5, 6, 7, 8);
    }
  }
  return data.bytes;
}

// All files by their place in the archive. `lists` are the game's own lists, see tables.mjs. With
// `heavy`, players and stadiums have as many triangles as fit into files of the real size.
export function matchFiles(lists, heavy = false) {
  const files = { [ABILITIES]: abilities() }, made = new Map();
  const animationsOf = (size) => animations(Math.min(255, Math.floor((size - 0x1000) / 0x40)), PLAYER_BONES, { player: true, different: size > 0x10000 ? 3 : 1 });
  const add = (list = [], make) => list.forEach(([, , offset], i) => { files[offset] ??= (size) => make(size, i); });
  const once = (name, make) => () => {
    if (!made.has(name)) {
      made.set(name, make());
    }
    return made.get(name);
  };
  add(lists.stadiums, (size) => {
    const more = heavy ? Math.min(120, Math.floor((size - 800000) / 4400)) : 0;
    return once(`stadium ${more}`, () => stadium(more))();
  });
  add(lists.extras, (size, i) => parts(EXTRAS[i], EXTRA_BONES[i], i === TOY_FIELD));
  add(lists.things, once('things', things));
  add(lists.effects, effects);
  add(lists.moreEffects, moreEffects);
  add(lists.cameras, cameras);
  add(lists.toyField, toyField);
  add(lists.fieldThings, fieldThings);
  add(lists.oneThing, () => bundle(...boxModel(0.3), textureFile(tiles(4, 16, 16))));
  add(lists.signs, signs);
  add(lists.practice, practice);
  add(lists.pack, (size) => storage(size, lists.packed, animationsOf));
  // A player has 19 files: a detailed and a simple model, then animations.
  add(lists.players, (size, i) => {
    const kind = i % 19, number = Math.floor(i / 19) % 4;
    if (kind < 2 && heavy) {
      const larger = once(`${number} ${kind} heavy`, () => player(number, kind === 1, [null], { steps: 2 }))();
      if (larger.length <= size) {
        return larger;
      }
    }
    return once(`${kind < 2 ? `${number} ${kind}` : size}`, () => (kind < 2 ? player(number, kind === 1)
      : kind === 14 ? animations(8, PLAYER_BONES, { player: true, different: 1, keys: 2 }) : animationsOf(size)))();
  });
  add(lists.menuPlayers, (size, i) => once(`menu ${i % 4}`, () => menuPlayer(i % 4))());
  return files;
}
