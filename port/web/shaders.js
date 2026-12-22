// Writes the GLSL for one setting of the console's graphics registers.
//
// The key comes from build_pipeline in port/src/host/state.c, which only includes what affects
// the picture. This end leaves out every calculation whose result is not used, because phones
// have weak shader compilers and pay for each instruction in each pixel.

// Change this whenever the meaning of a pipeline's key changes. Browsers keep keys from
// earlier games.
export const SHADER_VERSION = 1;

// Vertex attributes that a buffer can have, as in port/src/host/gpu.h.
export const HAS = { CLIP: 1, MATRIX: 2, NORMAL: 4, TANGENTS: 8, COLOR0: 0x10, COLOR1: 0x20, TEX0: 0x100 };

// Attribute locations are the same in all shaders, so all can use the same buffers.
export const LOCATION = { position: 0, matrix: 1, normal: 2, second: 3, third: 4, color0: 5, color1: 6, tex0: 7 };

// Uniform blocks in the order of their binding points.
export const BLOCKS = ['Transform', 'Palette', 'Lights', 'Texgen', 'Tev', 'Indirect'];

const ALWAYS = 7, TEST_ALWAYS = 0x3F;
const TEXGEN = { PROJECT: 1 << 1, IDENTITY: 1 << 20, POST: 1 << 21, NORMALIZE: 1 << 22 };

export function readKey(words) {
  let at = 3;
  const [first, second, used] = words;
  const key = {
    coords: first & 15,
    channels: first >> 4 & 3,
    flat: (first >> 13 & 1) === 1, // vertices were transformed on the CPU
    alpha: (first >> 14 & 1) === 1, // the alpha result is needed for blending
    alphaTest: second & 0xFF,
    orthographicFog: (second >> 8 & 1) === 1,
    fog: second >> 9 & 7,
    scaledMaps: second >> 12 & 0xFF, // texture coordinates count other units than this texture's size
    biasedMaps: second >>> 20 & 0xFF, // level of detail bias
    usedCoords: used & 0xFF,
    usedChannels: used >> 8 & 3,
    attributes: 0,
    lighting: [],
    texgens: [],
    stages: [],
    indirect: [],
  };
  if (key.flat) {
    key.attributes = HAS.CLIP | key.usedChannels * HAS.COLOR0 | key.usedCoords * HAS.TEX0;
  } else {
    key.attributes = words[at++];
    for (let c = 0; c < key.channels; c++) {
      const word = words[at++];
      key.lighting.push({ color: word & 0x7FFF, alpha: word >> 16 & 0x7FFF });
    }
    for (let c = 0; c < key.coords; c++) {
      key.texgens.push(words[at++]);
    }
  }
  for (let count = (first >> 6 & 15) + 1; count > 0; count--) {
    key.stages.push({ color: words[at], alpha: words[at + 1], order: words[at + 2], indirect: words[at + 3] });
    at += 4;
  }
  for (let i = 0, count = first >> 10 & 7; i < count; i++) {
    const order = words[at] >> (6 * i), scale = words[at + 1] >> (8 * i);
    key.indirect.push({ map: order & 7, coord: order >> 3 & 7, s: scale & 15, t: scale >> 4 & 15 });
  }
  return key;
}

// ---- Vertex stage ----

const VERTEX_BLOCKS = {
  Transform: 'vec4 clip[4]; vec4 model[3]; vec4 turn[3]; vec4 ambient[2]; vec4 material[2];',
  Palette: 'vec4 bones[30]; vec4 boneTurns[30];',
  Lights: 'vec4 lights[40];', // each: color, cosine attenuation, distance attenuation, position, direction
};

const rows = (matrix, vector, count = 3) =>
  `vec${count}(${Array.from({ length: count }, (_, i) => `dot(${matrix(i)}, ${vector})`).join(', ')})`;

// How bright one light makes a vertex, before its color.
function lightFunction(name, attenuation, diffuse) {
  const lines = [`float ${name}(int at) {`, '  vec3 to = lights[at + 3].xyz - eye;'];
  if (attenuation === 3) { // spotlight
    lines.push(
      '  float square = dot(to, to), far = sqrt(square);',
      '  to /= far;',
      '  float cosine = max(0.0, dot(to, lights[at + 4].xyz));',
      '  float bright = max(0.0, dot(lights[at + 1].xyz, vec3(1.0, cosine, cosine * cosine)))',
      '    / dot(lights[at + 2].xyz, vec3(1.0, far, square));');
  } else {
    lines.push('  float square = dot(to, to);', '  to = square > 0.0 ? to * inversesqrt(square) : normal;');
    if (attenuation === 1) { // specular
      const distance = diffuse === 0 ? 'lights[at + 2].xyz' : 'normalize(lights[at + 2].xyz)';
      lines.push(
        '  float shine = dot(normal, to) >= 0.0 ? max(0.0, dot(normal, lights[at + 4].xyz)) : 0.0;',
        '  vec3 powers = vec3(1.0, shine, shine * shine);',
        `  float bright = max(0.0, dot(lights[at + 1].xyz, powers)) / dot(${distance}, powers);`);
    } else {
      lines.push('  float bright = 1.0;');
    }
  }
  const facing = { 0: 'bright', 1: 'bright * dot(to, normal)', 2: 'bright * max(0.0, dot(to, normal))' };
  lines.push(`  return ${facing[diffuse] ?? 'bright'};`, '}');
  return lines.join('\n');
}

function vertexShader(key) {
  const { attributes } = key;
  const inputs = [], outputs = [], functions = [], main = [], blocks = new Set();
  const has = (attribute) => (attributes & attribute) !== 0;
  const input = (type, name, location) => inputs.push(`layout(location = ${location}) in ${type} a_${name};`);

  if (key.flat) {
    input('vec4', 'position', LOCATION.position);
    main.push('gl_Position = a_position;');
    for (let c = 0; c < 2; c++) {
      if (key.usedChannels >> c & 1) {
        input('vec4', `color${c}`, LOCATION.color0 + c);
        outputs.push(`out mediump vec4 v_color${c};`);
        main.push(`v_color${c} = a_color${c};`);
      }
    }
    for (let c = 0; c < 8; c++) {
      if (key.usedCoords >> c & 1) {
        input('vec2', `tex${c}`, LOCATION.tex0 + c);
        outputs.push(`out vec2 v_tex${c};`);
        main.push(`v_tex${c} = a_tex${c};`);
      }
    }
    return assemble({ inputs, outputs, functions, main, blocks: [] });
  }

  input('vec3', 'position', LOCATION.position);
  blocks.add('Transform');
  main.push('vec4 position = vec4(a_position, 1.0);');
  if (has(HAS.MATRIX)) {
    input('uint', 'matrix', LOCATION.matrix);
    blocks.add('Palette');
    main.push('int bone = int(a_matrix) * 3;', `eye = ${rows((i) => `bones[bone + ${i}]`, 'position')};`,
      `gl_Position = ${rows((i) => `clip[${i}]`, 'vec4(eye, 1.0)', 4)};`);
  } else {
    main.push(`gl_Position = ${rows((i) => `clip[${i}]`, 'position', 4)};`);
  }

  const vectors = ['normal', 'second', 'third'];
  const vectorInputs = new Set();
  const vector = (i) => {
    if (!has(i === 0 ? HAS.NORMAL : HAS.TANGENTS)) {
      return 'vec3(0.0)';
    }
    if (!vectorInputs.has(i)) {
      vectorInputs.add(i);
      input('vec4', vectors[i], LOCATION.normal + i);
    }
    return `a_${vectors[i]}`;
  };
  const turned = (i) => rows((r) => (has(HAS.MATRIX) ? `boneTurns[bone + ${r}].xyz` : `turn[${r}].xyz`), `${vector(i)}.xyz`);

  // Which parts of the calculation are needed at all.
  const lit = (word) => (word & 2) !== 0;
  const usedTexgens = key.texgens.map((word, c) => ({ word, c })).filter(({ c }) => key.usedCoords >> c & 1);
  const emboss = usedTexgens.some(({ word }) => (word >> 4 & 7) === 1);
  const channels = [0, 1].filter((c) => key.usedChannels >> c & 1);
  const anyLit = channels.some((c) => key.lighting[c] && (lit(key.lighting[c].color) || lit(key.lighting[c].alpha)));
  let globals = has(HAS.MATRIX) ? ['vec3 eye;'] : [];
  if (anyLit || emboss) {
    blocks.add('Lights');
    globals = ['vec3 eye, normal;'];
    if (!has(HAS.MATRIX)) {
      main.push(`eye = ${rows((i) => `model[${i}]`, 'position')};`);
    }
    main.push(`normal = ${turned(0)};`, 'normal *= inversesqrt(max(dot(normal, normal), 1e-20));');
  }

  // Colors
  const vertexColors = [0, 1].map((c) => {
    const from = has(HAS.COLOR0 << c) ? c : has(HAS.COLOR0) ? 0 : -1;
    return from < 0 ? 'vec4(1.0)' : `a_color${from}`;
  });
  for (let c = 0; c < 2; c++) {
    if (has(HAS.COLOR0 << c)) {
      input('vec4', `color${c}`, LOCATION.color0 + c);
    }
  }
  const brightness = new Map(); // light functions by kind
  const lightSum = (control, part, c) => {
    const ambient = control & 0x40 ? vertexColors[c] : `ambient[${c}]`;
    const kind = control >> 7 & 15, name = `light${kind}`;
    if (!brightness.has(kind)) {
      brightness.set(kind, lightFunction(name, control >> 9 & 3, control >> 7 & 3));
    }
    const mask = control >> 2 & 15 | (control >> 11 & 15) << 4;
    let sum = `${ambient}${part}`;
    for (let i = 0; i < 8; i++) {
      if (mask >> i & 1) {
        sum += ` + ${name}(${i * 5}) * lights[${i * 5}]${part}`;
      }
    }
    return `clamp(${sum}, 0.0, 1.0)`;
  };
  for (const c of channels) {
    outputs.push(`out mediump vec4 v_color${c};`);
    const control = key.lighting[c];
    if (!control) {
      main.push(`v_color${c} = ${vertexColors[c]};`);
      continue;
    }
    const { color, alpha } = control;
    const material = (word) => (word & 1 ? vertexColors[c] : `material[${c}]`);
    const shade = (word, part) => material(word) + part + (lit(word) ? ` * ${lightSum(word, part, c)}` : '');
    if (color === alpha) {
      main.push(`v_color${c} = ${shade(color, '')};`);
    } else {
      main.push(`v_color${c} = vec4(${shade(color, '.rgb')}, ${shade(alpha, '.a')});`);
    }
  }
  functions.push(...brightness.values());

  // Texture coordinates
  const post = usedTexgens.some(({ word }) => word & TEXGEN.POST);
  let moved = false;
  for (const { word, c } of usedTexgens) {
    const type = word >> 4 & 7, wide = isProjected(word);
    outputs.push(`out vec${wide ? 3 : 2} v_tex${c};`);
    if (type === 1) { // embossing: move the coordinate toward the light
      const light = (word >> 15 & 7) * 5 + 3, from = word >> 12 & 7;
      main.push(`{ vec3 to = normalize(lights[${light}].xyz - eye);`,
        `  v_tex${c} = v_tex${from}.xy + vec2(dot(to, ${turned(1)}), dot(to, ${turned(2)})); }`);
      continue;
    }
    if (type >= 2) { // a color as coordinates
      main.push(`v_tex${c} = v_color${type - 2 & 1}.rg;`);
      continue;
    }
    const row = word >> 7 & 31;
    let source = 'vec2(0.0)', depth = '1.0';
    if (row >= 5 && row < 13) {
      source = has(HAS.TEX0 << (row - 5)) ? `a_tex${row - 5}` : source;
    } else if (row < 5 && row !== 2) {
      const value = row === 0 ? 'a_position' : vector(row === 1 ? 0 : row - 2);
      source = `${value}.xy`;
      depth = word & 4 ? `${value}.z` : depth;
    }
    const matrix = (first, count) => rows((i) => `texgen[${first + i}]`, 'from', count);
    if (word & TEXGEN.IDENTITY && !wide) {
      main.push(`v_tex${c} = ${source};`);
      continue;
    }
    main.push(`from = vec4(${source}, ${depth}, 1.0);`);
    moved ||= (word & (TEXGEN.IDENTITY | TEXGEN.POST)) !== TEXGEN.IDENTITY;
    if (!wide) {
      main.push(`v_tex${c} = ${matrix(c * 3, 2)};`);
      continue;
    }
    if (!(word & TEXGEN.IDENTITY)) {
      main.push(word & TEXGEN.PROJECT ? `from.xyz = ${matrix(c * 3)};` : `from.xyz = vec3(${matrix(c * 3, 2)}, 1.0);`);
    }
    if (word & TEXGEN.NORMALIZE) {
      main.push('from.xyz = normalize(from.xyz);');
    }
    main.push(`v_tex${c} = ${word & TEXGEN.POST ? matrix((key.coords + c) * 3) : 'from.xyz'};`);
  }
  if (main.some((line) => line.startsWith('from'))) {
    main.unshift('vec4 from;');
  }
  for (let i = 0; i < 8; i++) {
    if (has(HAS.TEX0 << i) && usedTexgens.some(({ word }) => (word >> 4 & 7) === 0 && (word >> 7 & 31) === i + 5)) {
      input('vec2', `tex${i}`, LOCATION.tex0 + i);
    }
  }
  const declarations = [...blocks].map((name) => block(name, VERTEX_BLOCKS[name]));
  if (moved) {
    declarations.push(block('Texgen', `vec4 texgen[${key.coords * (post ? 6 : 3)}];`));
  }
  return assemble({ inputs, outputs, functions: [...globals, ...functions], main, blocks: declarations });
}

// Whether a coordinate has to be divided in every pixel.
function isProjected(word) {
  return (word >> 4 & 7) === 0 && (word & (TEXGEN.PROJECT | TEXGEN.POST | TEXGEN.NORMALIZE)) !== 0;
}

const block = (name, members) => `layout(std140) uniform ${name} { ${members} };`;

function assemble({ inputs, outputs, functions, main, blocks, precision = 'highp' }) {
  return [
    '#version 300 es',
    `precision ${precision} float;`,
    'precision highp int;',
    ...blocks,
    ...inputs,
    ...outputs,
    ...functions,
    'void main() {',
    ...main.map((line) => `  ${line}`),
    '}',
    '',
  ].join('\n');
}

// ---- Pixel stage ----

// Values carry what is known about them: `value` if they are constant, `scalar` if they have
// one component, `wide` if they may be outside of 0 to 1.
const constant = (value) => ({ code: number(value), value, scalar: true });
const number = (value) => (Number.isInteger(value) ? `${value}.0` : `${value}`);
const ZERO = constant(0), ONE = constant(1);

// The console's registers wrap around when they are used as anything but the last input.
const inside = (x) => (x.wide ? { code: `wrap(${x.code})`, scalar: x.scalar } : x);

function multiply(x, y) {
  if (x.value === 0 || y.value === 0) {
    return ZERO;
  }
  if (x.value === 1 || y.value === 1) {
    return x.value === 1 ? y : x;
  }
  if (x.value !== undefined && y.value !== undefined) {
    return constant(x.value * y.value);
  }
  return { code: `${x.code} * ${y.code}`, scalar: x.scalar && y.scalar };
}

const oneMinus = (x) => (x.value !== undefined ? constant(1 - x.value) : { code: `(1.0 - ${x.code})`, scalar: x.scalar });

function blendValues(a, b, c, size) {
  if (c.value === 0 || a.code === b.code) {
    return a;
  }
  if (c.value === 1) {
    return b;
  }
  if (a.value === 0) {
    return multiply(b, c);
  }
  if (b.value === 0) {
    return multiply(a, oneMinus(c));
  }
  const full = (x) => (x.scalar && size === 3 ? `vec3(${x.code})` : x.code);
  return { code: `mix(${full(a)}, ${full(b)}, ${c.scalar ? c.code : full(c)})`, scalar: size === 1 };
}

// One half of a texture stage: d ± (a to b by c), plus a bias, times a scale.
function combine({ a, b, c, d }, control, size, compared) {
  const bias = control >> 12 & 3, subtract = (control >> 14 & 1) === 1, clamped = (control >> 15 & 1) === 1;
  const shift = control >> 16 & 3;
  let result;
  if (bias === 3) { // add c if a comparison holds
    result = { code: compare(a, b, shift, subtract, size, compared, c), scalar: false, wide: false };
    result = d.value === 0 ? result : { code: `${d.code} + ${result.code}`, scalar: size === 1, wide: true };
  } else {
    result = blendValues(a, b, c, size);
    if (subtract) {
      result = result.value === 0 ? d : { code: `${d.code} - ${paren(result)}`, scalar: d.scalar && result.scalar, wide: true };
    } else if (d.value !== 0) {
      result = result.value === 0 ? d : { code: `${d.code} + ${result.code}`, scalar: d.scalar && result.scalar, wide: true };
    }
    if (bias !== 0) {
      result = { code: `${result.code} ${bias === 1 ? '+' : '-'} 0.50196`, scalar: result.scalar, wide: true };
    }
    if (shift !== 0) {
      const wide = shift !== 3 || result.wide;
      result = { code: `(${result.code}) * ${['', '2.0', '4.0', '0.5'][shift]}`, scalar: result.scalar, wide };
    }
  }
  if (result.wide && clamped) {
    result = { code: `clamp(${result.code}, 0.0, 1.0)`, scalar: result.scalar };
  }
  return result;
}

const paren = (x) => (x.value !== undefined || /^[\w.[\]()]+$/.test(x.code) ? x.code : `(${x.code})`);

function compare(a, b, shift, equal, size, compared, c) {
  const full = (x, count) => (x.scalar && count > 1 ? `vec3(${x.code})` : x.code);
  if (shift === 3) { // every component on its own
    const [x, y] = [full(a, size), full(b, size)];
    const difference = `floor((${x}) * 255.0 + 0.5) - floor((${y}) * 255.0 + 0.5)`;
    const holds = equal ? `1.0 - min(abs(${difference}), 1.0)` : `clamp(${difference}, 0.0, 1.0)`;
    return `(${holds}) * ${c.code}`;
  }
  const weights = ['vec3(1.0, 0.0, 0.0)', 'vec3(1.0, 256.0, 0.0)', 'vec3(1.0, 256.0, 65536.0)'][shift];
  const total = (x) => `dot(floor(${full(x, 3)} * 255.0 + 0.5), ${weights})`;
  const zero = size === 3 ? 'vec3(0.0)' : '0.0';
  return `(${total(compared.a)} ${equal ? '==' : '>'} ${total(compared.b)} ? ${full(c, size)} : ${zero})`;
}

const LETTERS = 'rgba';
const PIXEL_BLOCKS = {
  Tev: 'vec4 registers[4]; vec4 constants[4]; vec4 references; highp vec4 fog; vec4 fogColor;',
  Indirect: 'highp vec4 matrices[6]; highp vec4 adjust[8]; highp vec4 texels[8];',
};

function konst(select, part) {
  if (select < 8) {
    return constant(1 - select / 8);
  }
  if (part === 'rgb' && select >= 12 && select < 16) {
    return { code: `constants[${select - 12}].rgb` };
  }
  return select < 16 ? ZERO : { code: `constants[${select & 3}].${LETTERS[select - 16 >> 2]}`, scalar: true };
}

function pixelShader(key) {
  const blocks = new Set(), samplers = new Set(), helpers = new Set(), main = [];
  const { stages } = key;

  // Colors and alphas of the registers are separate variables.
  const state = { rgb: [], a: [] };
  for (let r = 0; r < 4; r++) {
    state.rgb.push({ code: `registers[${r}].rgb` });
    state.a.push({ code: `registers[${r}].a`, scalar: true });
  }
  const last = stages[stages.length - 1];
  const live = findLive(stages, key.alpha || key.alphaTest !== TEST_ALWAYS);

  // ---- Coordinates and textures ----
  const coordinates = new Map();
  const coordinate = (c) => {
    if (!(key.usedCoords >> c & 1)) {
      return 'vec2(0.0)';
    }
    if (!coordinates.has(c)) {
      if (!key.flat && isProjected(key.texgens[c])) {
        main.push(`highp vec2 at${c} = v_tex${c}.z == 0.0 ? clamp(v_tex${c}.xy * 0.5, -1.0, 1.0) : v_tex${c}.xy / v_tex${c}.z;`);
        coordinates.set(c, `at${c}`);
      } else {
        coordinates.set(c, `v_tex${c}`);
      }
    }
    return coordinates.get(c);
  };
  const sample = (map, at) => {
    samplers.add(map);
    if (key.biasedMaps >> map & 1) {
      blocks.add('Indirect');
      return `texture(map${map}, ${at}, adjust[${map}].z)`;
    }
    return `texture(map${map}, ${at})`;
  };
  const scaled = (map, at) => {
    if (key.scaledMaps >> map & 1) {
      blocks.add('Indirect');
      return `${at} * adjust[${map}].xy`;
    }
    return at;
  };
  const indirectSamples = new Map();
  const indirectSample = (i) => {
    if (!indirectSamples.has(i)) {
      const { map, coord, s, t } = key.indirect[i];
      const shrink = s || t ? ` * vec2(${number(2 ** -s)}, ${number(2 ** -t)})` : '';
      main.push(`highp vec3 offset${i} = floor(${sample(map, scaled(map, coordinate(coord)) + shrink)}.abg * 255.0 + 0.5);`);
      indirectSamples.set(i, `offset${i}`);
    }
    return indirectSamples.get(i);
  };
  // Textures move by what an indirect stage read. All in texels of the stage's own texture.
  let previousMove = null;
  const moved = (stage, s, map, at) => {
    const command = stage.indirect, format = command >> 2 & 3, bias = command >> 4 & 7, matrix = command >> 9 & 15;
    const wraps = [command >> 13 & 7, command >> 16 & 7];
    blocks.add('Indirect');
    let base = scaled(map, at);
    if (wraps[0] || wraps[1]) {
      const wrap = (w, axis) => {
        const position = `(${base}).${axis}`;
        return w === 0 ? position : w > 5 ? '0.0'
          : `mod(${position} / texels[${map}].${axis}, ${number(512 >> w)}) * texels[${map}].${axis}`;
      };
      base = `vec2(${wrap(wraps[0], 'x')}, ${wrap(wraps[1], 'y')})`;
    }
    let move = null;
    if (matrix & 3 && key.indirect[command & 3]) {
      let value = indirectSample(command & 3);
      if (format) {
        value = `floor(${value} / ${number([1, 8, 16, 32][format])})`;
      }
      if (bias) {
        const amount = format ? '1.0' : '-128.0';
        value = `(${value} + vec3(${[1, 2, 4].map((bit) => (bias & bit ? amount : '0.0')).join(', ')}))`;
      }
      const m = ((matrix & 3) - 1) * 2, kind = matrix >> 2;
      move = kind === 0
        ? `vec2(dot(matrices[${m}].xyz, ${value}), dot(matrices[${m + 1}].xyz, ${value}))`
        : `${scaled(map, at)} / texels[${map}].xy * ${value}.${kind === 1 ? 'x' : 'y'} * (matrices[${m}].w / 256.0)`;
    }
    if (command >> 20 & 1 && previousMove) {
      move = move ? `${previousMove} + ${move}` : previousMove;
    }
    if (move) {
      main.push(`highp vec2 move${s} = ${move};`);
      previousMove = `move${s}`;
      return `${base} + move${s} * texels[${map}].xy`;
    }
    return base;
  };

  // ---- Stages ----
  const samples = new Map(); // textures that several stages read at the same place
  stages.forEach((stage, s) => {
    const { order } = stage;
    const map = order & 7, coord = order >> 3 & 7, textured = (order & 0x40) !== 0;
    const { rgb: needsColor, a: needsAlpha } = live[s];
    if (!needsColor && !needsAlpha) {
      return;
    }
    let texel = null;
    const texture = () => {
      if (texel === null) {
        const at = stage.indirect ? moved(stage, s, map, coordinate(coord)) : scaled(map, coordinate(coord));
        const code = sample(map, at);
        if (!samples.has(code)) {
          samples.set(code, `texel${s}`);
          main.push(`mediump vec4 texel${s} = ${code};`);
        }
        texel = samples.get(code);
      }
      return texel;
    };
    const swizzle = (table, index) => LETTERS[table >> (2 * index) & 3];
    const textureTable = order >> 18 & 0xFF, rasterTable = order >> 10 & 0xFF, channel = order >> 7 & 7;
    const part = (code, table, alpha) =>
      alpha ? { code: `${code}.${swizzle(table, 3)}`, scalar: true }
        : { code: `${code}.${swizzle(table, 0)}${swizzle(table, 1)}${swizzle(table, 2)}` };
    const textureInput = (alpha) => (textured ? part(texture(), textureTable, alpha) : ONE);
    const rasterInput = (alpha) => {
      if (channel < 2) {
        return key.usedChannels >> channel & 1 ? part(`v_color${channel}`, rasterTable, alpha) : ZERO;
      }
      const select = stage.indirect >> 7 & 3;
      if ((channel === 5 || channel === 6) && select && key.indirect[stage.indirect & 3]) {
        const step = [8, 32, 16, 8][stage.indirect >> 2 & 3];
        const value = `floor(${indirectSample(stage.indirect & 3)}.${'xyz'[select - 1]} / ${number(step)})`;
        return { code: `(${value} * ${number(channel === 5 ? step / 255 : 1 / (256 / step - 1))})`, scalar: true };
      }
      return ZERO;
    };
    const colorSelect = stage.alpha >> 20 & 31, alphaSelect = order >> 26 & 31;

    const inputs = {
      rgb: (i) => {
        if (i < 8) {
          return i & 1 ? state.a[i >> 1] : state.rgb[i >> 1];
        }
        return [() => textureInput(false), () => textureInput(true), () => rasterInput(false), () => rasterInput(true),
          () => ONE, () => constant(0.5), () => konst(colorSelect, 'rgb'), () => ZERO][i - 8]();
      },
      a: (i) => (i < 4 ? state.a[i]
        : [() => textureInput(true), () => rasterInput(true), () => konst(alphaSelect, 'a'), () => ZERO][i - 4]()),
    };
    // Only inputs that matter are looked up, because a look-up may emit a texture read.
    const colorOperands = () => operands(stage.color, 4, 0xF, inputs.rgb, constantColor(colorSelect));
    const alphaOperands = () => operands(stage.alpha, 3, 0x7, inputs.a, constantAlpha(alphaSelect));
    const results = [];
    let comparedInputs = null;
    if (needsColor) {
      const values = colorOperands();
      comparedInputs = values;
      const control = stage.color >> 4 & 0xFFFFF;
      results.push(['rgb', stage.color >> 22 & 3, combine(values, control, 3, values)]);
    }
    if (needsAlpha) {
      const values = alphaOperands();
      if ((stage.alpha >> 12 & 3) === 3 && (stage.alpha >> 16 & 3) !== 3) {
        comparedInputs ??= colorOperands();
      }
      results.push(['a', stage.alpha >> 18 & 3, combine(values, stage.alpha, 1, comparedInputs)]);
    }
    for (const [half, target, result] of results) {
      const name = `${half === 'rgb' ? 'color' : 'alpha'}${s}`;
      const type = half === 'rgb' ? 'vec3' : 'float';
      const code = half === 'rgb' && result.scalar ? `vec3(${result.code})` : result.code;
      const simple = result.value !== undefined || /^[\w.[\]]+$/.test(result.code);
      if (!simple) {
        main.push(`mediump ${type} ${name} = ${code};`);
      }
      state[half][target] = simple ? result : { code: name, scalar: half === 'a', wide: result.wide };
    }
  });

  // ---- Output ----
  const { rgb, a } = { rgb: state.rgb[last.color >> 22 & 3], a: state.a[last.alpha >> 18 & 3] };
  let color = rgb.scalar ? `vec3(${rgb.code})` : rgb.code;
  if (key.fog) {
    blocks.add('Tev');
    main.push(key.orthographicFog ? 'highp float far = gl_FragCoord.z * fog.x - fog.z;'
      : 'highp float far = fog.x / (fog.y - gl_FragCoord.z) - fog.z;');
    const amount = {
      4: '1.0 - exp2(-8.0 * haze)', 5: '1.0 - exp2(-8.0 * haze * haze)',
      6: 'exp2(-8.0 * (1.0 - haze))', 7: 'exp2(-8.0 * (1.0 - haze) * (1.0 - haze))',
    }[key.fog] ?? 'haze';
    main.push('mediump float haze = clamp(far, 0.0, 1.0);');
    color = `mix(${rgb.wide ? `clamp(${color}, 0.0, 1.0)` : color}, fogColor.rgb, ${amount})`;
  }
  main.push(`result = vec4(${color}, ${key.alpha ? a.code : '1.0'});`);
  if (key.alphaTest !== TEST_ALWAYS) {
    // Last, because a test that never passes would leave a shader without any output.
    main.push(`if (${alphaTestFails(key.alphaTest, a.code)}) discard;`);
    blocks.add('Tev');
  }

  const text = main.join('\n');
  if (/\b(registers|constants)\[/.test(text)) {
    blocks.add('Tev');
  }
  if (text.includes('wrap(')) {
    helpers.add('vec3 wrap(vec3 v) { return fract(v * 0.99609375 + 0.001953125) * 1.00392157 - 0.00196078; }');
    helpers.add('float wrap(float v) { return fract(v * 0.99609375 + 0.001953125) * 1.00392157 - 0.00196078; }');
  }
  const inputs = [];
  for (let c = 0; c < 2; c++) {
    if (text.includes(`v_color${c}`)) {
      inputs.push(`in vec4 v_color${c};`);
    }
  }
  for (let c = 0; c < 8; c++) {
    if (text.includes(`v_tex${c}`)) {
      inputs.push(`in highp vec${!key.flat && isProjected(key.texgens[c]) ? 3 : 2} v_tex${c};`);
    }
  }
  const source = assemble({
    precision: 'mediump',
    blocks: [...blocks].map((name) => block(name, PIXEL_BLOCKS[name])),
    inputs: [...[...samplers].map((map) => `uniform sampler2D map${map};`), ...inputs],
    outputs: ['layout(location = 0) out vec4 result;'],
    functions: [...helpers],
    main,
  });
  return { source, samplers: [...samplers] };
}

const constantColor = (select) => ({ 12: 1, 13: 0.5, 14: select < 8 ? 1 - select / 8 : undefined, 15: 0 });
const constantAlpha = (select) => ({ 6: select < 8 ? 1 - select / 8 : undefined, 7: 0 });

// Which of a, b, c and d take part, by the same rules as blendValues.
function usedOperands(word, width, mask, constants, bias) {
  const [d, c, b, a] = [0, 1, 2, 3].map((i) => word >> (width * i) & mask);
  if (bias === 3) {
    return { a: true, b: true, c: true, d: true };
  }
  const value = (i) => constants[i];
  const all = { a: true, b: true, c: true, d: value(d) !== 0 };
  if (value(c) === 0 || a === b) {
    all.b = all.c = false;
    all.a = value(a) !== 0;
  } else if (value(c) === 1) {
    all.a = all.c = false;
    all.b = value(b) !== 0;
  } else if (value(a) === 0) {
    all.a = false;
    if (value(b) === 0) {
      all.b = all.c = false;
    }
  } else if (value(b) === 0) {
    all.b = false;
  }
  return all;
}

function operands(word, width, mask, look, constants) {
  // The key stores the alpha half without its lowest bits, which are not inputs.
  const [d, c, b, a] = [0, 1, 2, 3].map((i) => word >> (width * i) & mask);
  const bias = width === 4 ? word >> 16 & 3 : word >> 12 & 3;
  const used = usedOperands(word, width, mask, constants, bias);
  const get = (name, i) => (used[name] ? look(i) : constants[i] !== undefined ? constant(constants[i]) : { code: `unused${i}` });
  return { a: inside(get('a', a)), b: inside(get('b', b)), c: inside(get('c', c)), d: get('d', d) };
}

// Goes backwards from the output to find the stages whose results matter.
function findLive(stages, wantsAlpha) {
  const last = stages[stages.length - 1];
  let rgb = 1 << (last.color >> 22 & 3), a = wantsAlpha ? 1 << (last.alpha >> 18 & 3) : 0;
  const live = [];
  for (let s = stages.length - 1; s >= 0; s--) {
    const { color, alpha, order } = stages[s];
    const colorTarget = 1 << (color >> 22 & 3), alphaTarget = 1 << (alpha >> 18 & 3);
    const now = { rgb: (rgb & colorTarget) !== 0, a: (a & alphaTarget) !== 0 };
    live[s] = now;
    if (now.rgb) {
      rgb &= ~colorTarget;
    }
    if (now.a) {
      a &= ~alphaTarget;
    }
    const compareColors = now.a && (alpha >> 12 & 3) === 3 && (alpha >> 16 & 3) !== 3;
    if (now.rgb || compareColors) {
      const used = usedOperands(color, 4, 0xF, constantColor(alpha >> 20 & 31), color >> 16 & 3);
      ['d', 'c', 'b', 'a'].forEach((name, i) => {
        const input = color >> (4 * i) & 0xF;
        if (used[name] && input < 8) {
          if (input & 1) {
            a |= 1 << (input >> 1);
          } else {
            rgb |= 1 << (input >> 1);
          }
        }
      });
    }
    if (now.a) {
      const used = usedOperands(alpha, 3, 0x7, constantAlpha(order >> 26 & 31), alpha >> 12 & 3);
      ['d', 'c', 'b', 'a'].forEach((name, i) => {
        const input = alpha >> (3 * i) & 7;
        if (used[name] && input < 4) {
          a |= 1 << input;
        }
      });
    }
  }
  return live;
}

// References are 8-bit numbers. Half a step of tolerance makes up for rounding.
function alphaTestFails(test, alpha) {
  const holds = (how, reference) => {
    const half = '0.00196';
    return ['false', `${alpha} < ${reference} - ${half}`, `abs(${alpha} - ${reference}) < ${half}`, `${alpha} < ${reference} + ${half}`,
      `${alpha} > ${reference} + ${half}`, `abs(${alpha} - ${reference}) >= ${half}`, `${alpha} > ${reference} - ${half}`, 'true'][how];
  };
  const first = test & 7, second = test >> 3 & 7, join = test >> 6 & 3;
  const [x, y] = [holds(first, 'references.x'), holds(second, 'references.y')];
  if (join === 0) {
    return `!(${first === ALWAYS ? y : second === ALWAYS ? x : `${x} && ${y}`})`;
  }
  if (join === 1) {
    return `!(${first === 0 ? y : second === 0 ? x : `${x} || ${y}`})`;
  }
  return join === 2 ? `(${x}) == (${y})` : `(${x}) != (${y})`;
}

export function makeShaders(words) {
  const key = readKey(words);
  const pixel = pixelShader(key);
  return { vertex: vertexShader(key), pixel: pixel.source, samplers: pixel.samplers, attributes: key.attributes };
}
