// Draws what the game recorded (port/src/host/record.c) with WebGL 2.
//
// The picture is drawn into a texture first, with the top row at 0, because the game copies
// parts of the picture into its own textures. Presenting turns it over onto the canvas.
import { BLOCKS, HAS, LOCATION, makeShaders } from './shaders.js';

const OP = {
  END: 0, PIPELINE: 1, RASTER: 2, VIEWPORT: 3, SCISSOR: 4, TEXTURE: 5, UNIFORMS: 6, GEOMETRY: 7, DRAW: 8, COPY: 9,
  CLEAR: 10, PRESENT: 11, CONVERT: 12,
};
const SIZE = { [OP.PIPELINE]: 2, [OP.RASTER]: 2, [OP.VIEWPORT]: 7, [OP.SCISSOR]: 5, [OP.TEXTURE]: 4, [OP.UNIFORMS]: 4,
  [OP.GEOMETRY]: 3, [OP.DRAW]: 3, [OP.COPY]: 9, [OP.CLEAR]: 8, [OP.PRESENT]: 5, [OP.CONVERT]: 4 }; // and its colors
const COPY_COLOR = 0, COPY_ONCE = 0x100; // the game may keep this copy for long
const DXT1 = 4;

// The console's picture has at most 640 by 528 pixels.
export const WIDTH = 640, HEIGHT = 528;

const PAGE_VERTEX_BYTES = 0x200000, PAGE_INDEX_BYTES = 0x100000; // as in port/src/host/vertices.c
const WORK_UNIT = 8; // the game's textures use units 0 to 7

const FULL_SCREEN = `#version 300 es
precision highp float;
uniform vec4 box;
out vec2 at;
void main() {
  vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0;
  at = box.xy + corner * box.zw;
  gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}`;
const copyShader = (code) => `#version 300 es
precision mediump float;
uniform sampler2D source;
in highp vec2 at;
layout(location = 0) out vec4 result;
void main() {
  vec4 pixel = texture(source, at);
  result = ${code};
}`;
const COPY_CODE = ['pixel', 'vec4(dot(pixel.rgb, vec3(0.257, 0.504, 0.098)) + 0.0627)', 'pixel.rrrr', 'pixel.aaaa',
  'pixel.gggg', 'pixel.bbbb'];
// Looks up colors by the bits that the console would have kept of the red channel.
const CONVERT_SHADER = `#version 300 es
precision highp float;
uniform sampler2D source;
uniform sampler2D palette;
uniform int shift;
in vec2 at;
layout(location = 0) out vec4 result;
void main() {
  result = texelFetch(palette, ivec2(int(texture(source, at).r * 255.0 + 0.5) >> shift, 0), 0);
}`;

export function vertexStride(attributes) {
  let words = attributes & HAS.CLIP ? 4 : 3;
  for (const one of [HAS.MATRIX, HAS.NORMAL, HAS.COLOR0, HAS.COLOR1]) {
    words += attributes & one ? 1 : 0;
  }
  words += attributes & HAS.TANGENTS ? 2 : 0;
  for (let i = 0; i < 8; i++) {
    words += attributes & HAS.TEX0 << i ? 2 : 0;
  }
  return words * 4;
}

export class Renderer {
  // `options`: scale (size of a console pixel), onPipeline (called with the key of every new
  // shader, to prepare it before the game starts the next time), patience (how many frames may
  // lack something because its shader is not compiled yet).
  constructor(canvas, options = {}) {
    this.canvas = canvas;
    this.options = options;
    const gl = canvas.getContext('webgl2', {
      alpha: false, depth: false, stencil: false, antialias: false, preserveDrawingBuffer: options.keep ?? false,
      powerPreference: options.powerPreference ?? 'high-performance', failIfMajorPerformanceCaveat: false,
    });
    if (!gl) {
      throw new Error('This browser does not support WebGL 2.');
    }
    this.gl = gl;
    this.scale = options.scale ?? 1;
    this.black = false;
    this.keys = []; // by the game's number for the pipeline
    this.stats = { plays: 0, operations: 0, draws: 0, indices: 0, uploaded: 0, compiled: 0, waited: 0, missing: 0 };
    this.setup();
  }

  // Everything that a lost context takes along.
  setup() {
    const { gl } = this;
    this.s3tc = gl.getExtension('WEBGL_compressed_texture_s3tc');
    this.parallel = gl.getExtension('KHR_parallel_shader_compile');
    this.uniformAlignment = gl.getParameter(gl.UNIFORM_BUFFER_OFFSET_ALIGNMENT);
    this.shaders = new Map(); // by source
    this.programs = new Map(); // by key
    this.compiling = 0;
    this.pipelines = [];
    this.textures = [];
    this.samplers = new Map();
    this.pages = [];
    // The graphics processor may still read the last frames' buffers, so take turns.
    this.frames = Array.from({ length: 4 }, () => ({
      vertices: gl.createBuffer(), indices: gl.createBuffer(), uniforms: gl.createBuffer(), sizes: {}, arrays: new Map(),
    }));
    this.turn = 0;
    this.copyPrograms = [];
    this.palette = gl.createTexture();
    this.blank = gl.createTexture();
    gl.activeTexture(gl.TEXTURE0 + WORK_UNIT);
    gl.bindTexture(gl.TEXTURE_2D, this.blank);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(4));
    const factors = (color, opposite) => [gl.ZERO, gl.ONE, color, opposite, gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA,
      gl.DST_ALPHA, gl.ONE_MINUS_DST_ALPHA];
    this.sourceFactors = factors(gl.DST_COLOR, gl.ONE_MINUS_DST_COLOR);
    this.targetFactors = factors(gl.SRC_COLOR, gl.ONE_MINUS_SRC_COLOR);
    this.linear = this.makeSampler(0x90);
    this.nearest = this.makeSampler(0);
    this.empty = gl.createVertexArray();
    this.setScale(this.scale);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 4);
    gl.frontFace(gl.CCW); // clockwise on screen, but rows count downwards here
    gl.disable(gl.DITHER);
    gl.enable(gl.SCISSOR_TEST);
  }

  // The game's memory, again whenever it has grown.
  look(buffer) {
    this.bytes = new Uint8Array(buffer);
    this.shorts = new Uint16Array(buffer);
    this.words = new Uint32Array(buffer);
    this.integers = new Int32Array(buffer);
    this.floats = new Float32Array(buffer);
  }

  // Connects to a running game.
  attach(exports) {
    this.look(exports.memory.buffer);
    this.game = exports;
    exports.gpu_set_scale(this.scale);
    exports.gpu_set_uniform_alignment(this.uniformAlignment);
    exports.gpu_set_texture_options(this.s3tc ? 1 : 0, this.options.fullColor ? 1 : 0);
  }

  imports() {
    return {
      gl_pipeline: (id, key, words) => this.definePipeline(id, this.words.slice(key >> 2, (key >> 2) + words)),
      gl_texture: (...all) => this.uploadTexture(...all),
      gl_copy_texture: (id, width, height) => this.defineTarget(id, width, height),
      gl_delete_texture: (id) => this.deleteTexture(id),
      gl_static: (...all) => this.uploadMesh(...all),
      gl_play: (...all) => this.play(...all),
    };
  }

  // Size of a console pixel in the picture. Less than 1 helps slow graphics processors.
  setScale(scale) {
    const { gl } = this;
    this.scale = scale;
    const width = Math.ceil(WIDTH * scale), height = Math.ceil(HEIGHT * scale);
    this.drop(this.screen);
    const color = gl.createTexture(), depth = gl.createRenderbuffer(), framebuffer = gl.createFramebuffer();
    gl.activeTexture(gl.TEXTURE0 + WORK_UNIT);
    gl.bindTexture(gl.TEXTURE_2D, color);
    gl.texStorage2D(gl.TEXTURE_2D, 1, gl.RGBA8, width, height);
    gl.bindRenderbuffer(gl.RENDERBUFFER, depth);
    gl.renderbufferStorage(gl.RENDERBUFFER, gl.DEPTH_COMPONENT24, width, height);
    gl.bindFramebuffer(gl.FRAMEBUFFER, framebuffer);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, color, 0);
    gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.RENDERBUFFER, depth);
    this.screen = { width, height, color, depth, framebuffer };
    this.pendingClear = { x: 0, y: 0, width, height, color: 0xFF000000, depth: 1, masks: 3 };
    this.game?.gpu_set_scale(scale);
  }

  drop(screen) {
    if (screen) {
      this.gl.deleteFramebuffer(screen.framebuffer);
      this.gl.deleteTexture(screen.color);
      this.gl.deleteRenderbuffer(screen.depth);
    }
  }

  // ---- Shaders ----

  definePipeline(id, words) {
    this.keys[id] = words;
    this.pipelines[id] = this.program(words);
  }

  // Compiling goes on in the background until the shader is used.
  program(words) {
    const key = words.join();
    let program = this.programs.get(key);
    if (!program) {
      const { gl } = this;
      const { vertex, pixel, samplers } = makeShaders(words);
      const object = gl.createProgram();
      gl.attachShader(object, this.shader(gl.VERTEX_SHADER, vertex));
      gl.attachShader(object, this.shader(gl.FRAGMENT_SHADER, pixel));
      gl.linkProgram(object);
      program = { object, samplers, vertex, pixel, ready: false, waits: 0 };
      this.programs.set(key, program);
      this.compiling++;
      this.stats.compiled++;
      this.options.onPipeline?.(words);
    }
    return program;
  }

  shader(type, source) {
    let shader = this.shaders.get(source);
    if (!shader) {
      shader = this.gl.createShader(type);
      this.gl.shaderSource(shader, source);
      this.gl.compileShader(shader);
      this.shaders.set(source, shader);
    }
    return shader;
  }

  // Waits for the compiler if it is not done yet.
  finish(program) {
    const { gl } = this, started = performance.now();
    const { object } = program;
    program.ready = true;
    this.compiling--;
    if (!gl.getProgramParameter(object, gl.LINK_STATUS)) {
      program.broken = true;
      if (!gl.isContextLost()) {
        const [vertex, pixel] = gl.getAttachedShaders(object).map((shader) => gl.getShaderInfoLog(shader));
        this.report(`Shader error: ${gl.getProgramInfoLog(object)}\n${vertex}\n${pixel}\n${program.vertex}\n${program.pixel}`);
      }
      return;
    }
    BLOCKS.forEach((name, binding) => {
      const index = gl.getUniformBlockIndex(object, name);
      if (index !== gl.INVALID_INDEX) {
        gl.uniformBlockBinding(object, index, binding);
      }
    });
    gl.useProgram(object);
    for (const map of program.samplers) {
      gl.uniform1i(gl.getUniformLocation(object, `map${map}`), map);
    }
    program.vertex = program.pixel = null;
    this.stats.waited += performance.now() - started;
  }

  // A shader can take longer than several frames. Leaving out what it draws for a moment is
  // less of a nuisance than a picture that stands still.
  available(program) {
    const { gl, parallel } = this;
    if (!program.ready && (this.complete || !parallel || program.waits++ >= (this.options.patience ?? 0) ||
        gl.getProgramParameter(program.object, parallel.COMPLETION_STATUS_KHR))) {
      this.finish(program);
    }
    return program.ready && !program.broken;
  }

  // Whether the game keeps a part of this picture, which then has to be complete.
  keepsCopy(at) {
    const { words } = this;
    for (; words[at] !== OP.END; at += SIZE[words[at]] + (words[at] === OP.CONVERT ? words[at + 3] : 0)) {
      if (words[at] === OP.COPY && words[at + 2] & COPY_ONCE) {
        return true;
      }
    }
    return false;
  }

  report(message) {
    (this.options.onError ?? console.error)(message);
  }

  // Compiles shaders that earlier games needed. Resolves when the compiler is done with them.
  async prepare(keys, onProgress) {
    const { gl, parallel } = this;
    const waiting = keys.map((words) => this.program(words));
    for (let done = 0; done < waiting.length; done++) {
      const { object } = waiting[done];
      while (parallel && !gl.isContextLost() && !gl.getProgramParameter(object, parallel.COMPLETION_STATUS_KHR)) {
        await new Promise((resolve) => { setTimeout(resolve, 4); });
      }
      if (!waiting[done].ready) {
        this.finish(waiting[done]);
      }
      onProgress?.(done + 1, waiting.length);
      if (done % 8 === 7) {
        await new Promise((resolve) => { setTimeout(resolve, 0); });
      }
    }
  }

  simpleProgram(source) {
    const { gl } = this;
    const object = gl.createProgram();
    gl.attachShader(object, this.shader(gl.VERTEX_SHADER, FULL_SCREEN));
    gl.attachShader(object, this.shader(gl.FRAGMENT_SHADER, source));
    gl.linkProgram(object);
    if (!gl.getProgramParameter(object, gl.LINK_STATUS) && !gl.isContextLost()) {
      throw new Error(gl.getProgramInfoLog(object));
    }
    gl.useProgram(object);
    gl.uniform1i(gl.getUniformLocation(object, 'source'), WORK_UNIT);
    return { object, box: gl.getUniformLocation(object, 'box') };
  }

  // ---- Textures ----

  uploadTexture(id, format, level, width, height, row, rows, pitch, data) {
    const { gl } = this;
    let texture = this.textures[id];
    gl.activeTexture(gl.TEXTURE0 + WORK_UNIT);
    if (!texture) {
      texture = this.textures[id] = { object: gl.createTexture(), sizes: [] };
    }
    gl.bindTexture(gl.TEXTURE_2D, texture.object);
    const size = format * 0x1000000 + width * 0x1000 + height;
    const fresh = texture.sizes[level] !== size;
    if (row === 0) {
      texture.sizes[level] = size;
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAX_LEVEL, level);
    }
    this.stats.uploaded += rows * pitch;
    if (format === DXT1) {
      this.uploadBlocks(level, width, height, row, rows, pitch, data, fresh);
      return;
    }
    const [internal, layout, type, bytes] = [
      [gl.RGBA8, gl.RGBA, gl.UNSIGNED_BYTE, 4],
      [gl.LUMINANCE_ALPHA, gl.LUMINANCE_ALPHA, gl.UNSIGNED_BYTE, 2],
      [gl.RGB565, gl.RGB, gl.UNSIGNED_SHORT_5_6_5, 2],
      [gl.RGB5_A1, gl.RGBA, gl.UNSIGNED_SHORT_5_5_5_1, 2],
    ][format];
    const source = type === gl.UNSIGNED_BYTE ? this.bytes : this.shorts;
    const first = type === gl.UNSIGNED_BYTE ? data : data >> 1;
    if (pitch !== width) {
      gl.pixelStorei(gl.UNPACK_ROW_LENGTH, pitch);
    }
    const pixels = source.subarray(first, first + rows * pitch * bytes / source.BYTES_PER_ELEMENT);
    if (fresh && rows === height) {
      gl.texImage2D(gl.TEXTURE_2D, level, internal, width, height, 0, layout, type, pixels);
    } else {
      if (fresh && row === 0) {
        gl.texImage2D(gl.TEXTURE_2D, level, internal, width, height, 0, layout, type, null);
      }
      gl.texSubImage2D(gl.TEXTURE_2D, level, 0, row, width, rows, layout, type, pixels);
    }
    if (pitch !== width) {
      gl.pixelStorei(gl.UNPACK_ROW_LENGTH, 0);
    }
  }

  uploadBlocks(level, width, height, row, rows, pitch, data, fresh) {
    const { gl } = this, format = this.s3tc.COMPRESSED_RGB_S3TC_DXT1_EXT;
    const across = width + 3 >> 2, down = rows + 3 >> 2;
    let blocks = this.bytes.subarray(data, data + pitch * down * 8);
    if (pitch !== across) { // small levels do not fill the console's tiles
      const whole = blocks;
      blocks = new Uint8Array(across * down * 8);
      for (let y = 0; y < down; y++) {
        blocks.set(whole.subarray(y * pitch * 8, (y * pitch + across) * 8), y * across * 8);
      }
    }
    if (fresh && rows === height) {
      gl.compressedTexImage2D(gl.TEXTURE_2D, level, format, width, height, 0, blocks);
      return;
    }
    if (fresh && row === 0) {
      gl.compressedTexImage2D(gl.TEXTURE_2D, level, format, width, height, 0, new Uint8Array(across * (height + 3 >> 2) * 8));
    }
    gl.compressedTexSubImage2D(gl.TEXTURE_2D, level, 0, row, width, rows, format, blocks);
  }

  // A texture that receives a copy of the picture.
  defineTarget(id, width, height) {
    const { gl } = this;
    this.deleteTexture(id);
    const object = gl.createTexture(), framebuffer = gl.createFramebuffer();
    gl.activeTexture(gl.TEXTURE0 + WORK_UNIT);
    gl.bindTexture(gl.TEXTURE_2D, object);
    gl.texStorage2D(gl.TEXTURE_2D, 1, gl.RGBA8, Math.max(width, 1), Math.max(height, 1));
    gl.bindFramebuffer(gl.FRAMEBUFFER, framebuffer);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, object, 0);
    this.textures[id] = { object, framebuffer, width, height, sizes: [] };
  }

  deleteTexture(id) {
    const texture = this.textures[id];
    if (texture) {
      this.gl.deleteTexture(texture.object);
      if (texture.framebuffer) {
        this.gl.deleteFramebuffer(texture.framebuffer);
      }
      this.textures[id] = undefined;
    }
  }

  // The number holds the console's wrap and filter modes.
  makeSampler(key) {
    const { gl } = this;
    const wraps = [gl.CLAMP_TO_EDGE, gl.REPEAT, gl.MIRRORED_REPEAT, gl.REPEAT];
    const filters = [gl.NEAREST, gl.NEAREST_MIPMAP_NEAREST, gl.NEAREST_MIPMAP_LINEAR, gl.NEAREST, gl.LINEAR,
      gl.LINEAR_MIPMAP_NEAREST, gl.LINEAR_MIPMAP_LINEAR, gl.LINEAR];
    const sampler = gl.createSampler();
    gl.samplerParameteri(sampler, gl.TEXTURE_WRAP_S, wraps[key & 3]);
    gl.samplerParameteri(sampler, gl.TEXTURE_WRAP_T, wraps[key >> 2 & 3]);
    gl.samplerParameteri(sampler, gl.TEXTURE_MAG_FILTER, key & 0x10 ? gl.LINEAR : gl.NEAREST);
    gl.samplerParameteri(sampler, gl.TEXTURE_MIN_FILTER, filters[key >> 5 & 7]);
    if (key >> 8) {
      gl.samplerParameterf(sampler, gl.TEXTURE_MIN_LOD, (key >> 8 & 0xFF) / 16);
      gl.samplerParameterf(sampler, gl.TEXTURE_MAX_LOD, (key >> 16 & 0xFF) / 16);
    }
    return sampler;
  }

  // ---- Buffers ----

  uploadMesh(number, vertexOffset, vertexBytes, vertices, firstIndex, indexCount, indices) {
    const { gl } = this;
    let page = this.pages[number];
    gl.bindVertexArray(null);
    if (!page) {
      page = this.pages[number] = { vertices: gl.createBuffer(), indices: gl.createBuffer(), arrays: new Map() };
      gl.bindBuffer(gl.ARRAY_BUFFER, page.vertices);
      gl.bufferData(gl.ARRAY_BUFFER, PAGE_VERTEX_BYTES, gl.STATIC_DRAW);
      gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, page.indices);
      gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, PAGE_INDEX_BYTES, gl.STATIC_DRAW);
    }
    gl.bindBuffer(gl.ARRAY_BUFFER, page.vertices);
    gl.bufferSubData(gl.ARRAY_BUFFER, vertexOffset, this.bytes, vertices, vertexBytes);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, page.indices);
    gl.bufferSubData(gl.ELEMENT_ARRAY_BUFFER, firstIndex * 4, this.bytes, indices, indexCount * 4);
    this.stats.uploaded += vertexBytes + indexCount * 4;
  }

  fill(target, frame, name, data, bytes) {
    if (bytes === 0) {
      return;
    }
    const { gl } = this;
    gl.bindBuffer(target, frame[name]);
    if (bytes > (frame.sizes[name] ?? 0)) {
      frame.sizes[name] = Math.max(0x10000, 2 ** Math.ceil(Math.log2(bytes)));
      gl.bufferData(target, frame.sizes[name], gl.DYNAMIC_DRAW);
    }
    gl.bufferSubData(target, 0, this.bytes, data, bytes);
    this.stats.uploaded += bytes;
  }

  // Where a vertex shader finds its inputs in a pair of buffers.
  vertexArray(buffers, attributes) {
    const { gl } = this;
    const array = gl.createVertexArray();
    gl.bindVertexArray(array);
    gl.bindBuffer(gl.ARRAY_BUFFER, buffers.vertices);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, buffers.indices);
    const stride = vertexStride(attributes);
    let offset = 0;
    const add = (location, count, type, normalized, bytes) => {
      gl.enableVertexAttribArray(location);
      if (type === gl.UNSIGNED_INT) {
        gl.vertexAttribIPointer(location, count, type, stride, offset);
      } else {
        gl.vertexAttribPointer(location, count, type, normalized, stride, offset);
      }
      offset += bytes;
    };
    add(LOCATION.position, attributes & HAS.CLIP ? 4 : 3, gl.FLOAT, false, attributes & HAS.CLIP ? 16 : 12);
    if (attributes & HAS.MATRIX) {
      add(LOCATION.matrix, 1, gl.UNSIGNED_INT, false, 4);
    }
    for (let i = 0, count = attributes & HAS.NORMAL ? attributes & HAS.TANGENTS ? 3 : 1 : 0; i < count; i++) {
      add(LOCATION.normal + i, 4, gl.INT_2_10_10_10_REV, true, 4);
    }
    for (let i = 0; i < 2; i++) {
      if (attributes & HAS.COLOR0 << i) {
        add(LOCATION.color0 + i, 4, gl.UNSIGNED_BYTE, true, 4);
      }
    }
    for (let i = 0; i < 8; i++) {
      if (attributes & HAS.TEX0 << i) {
        add(LOCATION.tex0 + i, 2, gl.FLOAT, false, 8);
      }
    }
    buffers.arrays.set(attributes, array);
    return array;
  }

  // ---- Playback ----

  play(operations, vertices, vertexBytes, indices, indexBytes, uniforms, uniformBytes) {
    const { gl, words, integers, floats, stats } = this;
    this.turn = (this.turn + 1) % this.frames.length;
    const frame = this.frames[this.turn];
    gl.bindVertexArray(null);
    this.fill(gl.ARRAY_BUFFER, frame, 'vertices', vertices, vertexBytes);
    this.fill(gl.ELEMENT_ARRAY_BUFFER, frame, 'indices', indices, indexBytes);
    this.fill(gl.UNIFORM_BUFFER, frame, 'uniforms', uniforms, uniformBytes);
    this.forgetState();
    let at = operations >> 2, visible = false;
    this.complete = this.compiling > 0 && this.keepsCopy(at);
    for (;;) {
      stats.operations++;
      switch (words[at]) {
        case OP.PIPELINE: {
          const program = this.pipelines[words[at + 1]];
          visible = this.available(program);
          this.current = visible ? program.object : null;
          if (visible) {
            gl.useProgram(program.object);
          } else {
            stats.missing++;
          }
          at += 2;
          break;
        }
        case OP.RASTER:
          this.setRaster(words[at + 1]);
          at += 2;
          break;
        case OP.VIEWPORT:
          this.viewport = at + 1;
          gl.viewport(integers[at + 1], integers[at + 2], integers[at + 3], integers[at + 4]);
          gl.depthRange(floats[at + 5], floats[at + 6]);
          at += 7;
          break;
        case OP.SCISSOR:
          this.scissor = at + 1;
          gl.scissor(integers[at + 1], integers[at + 2], integers[at + 3], integers[at + 4]);
          at += 5;
          break;
        case OP.TEXTURE:
          this.bindTexture(words[at + 1], words[at + 2], words[at + 3]);
          at += 4;
          break;
        case OP.UNIFORMS:
          gl.bindBufferRange(gl.UNIFORM_BUFFER, words[at + 1], frame.uniforms, words[at + 2], words[at + 3]);
          at += 4;
          break;
        case OP.GEOMETRY: {
          const buffers = words[at + 1] === 0 ? frame : this.pages[words[at + 1]];
          this.array = buffers.arrays.get(words[at + 2]) ?? this.vertexArray(buffers, words[at + 2]);
          gl.bindVertexArray(this.array);
          at += 3;
          break;
        }
        case OP.DRAW:
          if (this.pendingClear) {
            this.applyClear();
          }
          if (visible) {
            gl.drawElements(gl.TRIANGLES, words[at + 2], gl.UNSIGNED_INT, words[at + 1] * 4);
            stats.draws++;
            stats.indices += words[at + 2];
          }
          at += 3;
          break;
        case OP.COPY:
          this.copy(...integers.subarray(at + 1, at + 9));
          at += 9;
          break;
        case OP.CLEAR: {
          if (this.pendingClear) {
            this.applyClear();
          }
          const [x, y, width, height, color] = integers.subarray(at + 1, at + 6);
          this.clear({ x, y, width, height, color, depth: floats[at + 6], masks: words[at + 7] });
          at += 8;
          break;
        }
        case OP.PRESENT:
          this.present(...integers.subarray(at + 1, at + 5));
          at += 5;
          break;
        case OP.CONVERT:
          this.convert(words[at + 1], words[at + 2], words.subarray(at + 4, at + 4 + words[at + 3]));
          at += 4 + words[at + 3];
          break;
        default:
          gl.bindVertexArray(null);
          this.forgetState();
          stats.plays++;
          return;
      }
    }
  }

  // The recorder starts from nothing in every playback.
  forgetState() {
    const { gl } = this;
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.screen.framebuffer);
    this.raster = undefined;
    this.viewport = this.scissor = 0;
    this.current = this.array = null;
  }

  // Our own drawing in between needs the previous state back.
  restoreState() {
    const { gl, integers, floats, viewport, scissor } = this;
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.screen.framebuffer);
    if (viewport) {
      gl.viewport(integers[viewport], integers[viewport + 1], integers[viewport + 2], integers[viewport + 3]);
      gl.depthRange(floats[viewport + 4], floats[viewport + 5]);
    }
    if (scissor) {
      gl.scissor(integers[scissor], integers[scissor + 1], integers[scissor + 2], integers[scissor + 3]);
    }
    const { raster } = this;
    if (raster !== undefined) {
      this.raster = undefined;
      this.setRaster(raster);
    }
    gl.useProgram(this.current);
    gl.bindVertexArray(this.array);
  }

  setRaster(raster) {
    const { gl } = this;
    const changed = this.raster === undefined ? ~0 : this.raster ^ raster;
    this.raster = raster;
    const toggle = (bit, capability) => {
      if (changed & bit) {
        if (raster & bit) {
          gl.enable(capability);
        } else {
          gl.disable(capability);
        }
      }
    };
    toggle(0x40, gl.BLEND);
    if (changed & 0xBF) {
      if (raster & 0x80) { // always the whole difference
        gl.blendEquation(gl.FUNC_REVERSE_SUBTRACT);
        gl.blendFunc(gl.ONE, gl.ONE);
      } else {
        gl.blendEquation(gl.FUNC_ADD);
        gl.blendFunc(this.sourceFactors[raster & 7], this.targetFactors[raster >> 3 & 7]);
      }
    }
    if (changed & 0x300) {
      const color = (raster & 0x100) !== 0;
      gl.colorMask(color, color, color, (raster & 0x200) !== 0);
    }
    toggle(0x400, gl.DEPTH_TEST);
    if (changed & 0x3800) {
      gl.depthFunc(gl.NEVER + (raster >> 11 & 7));
    }
    if (changed & 0x4000) {
      gl.depthMask((raster & 0x4000) !== 0);
    }
    if (changed & 0x18000) {
      const mode = raster >> 15 & 3;
      if (mode === 0) {
        gl.disable(gl.CULL_FACE);
      } else {
        gl.enable(gl.CULL_FACE);
        gl.cullFace([0, gl.BACK, gl.FRONT, gl.FRONT_AND_BACK][mode]);
      }
    }
  }

  bindTexture(unit, id, key) {
    const { gl } = this;
    let sampler = this.samplers.get(key);
    if (!sampler) {
      sampler = this.makeSampler(key);
      this.samplers.set(key, sampler);
    }
    gl.activeTexture(gl.TEXTURE0 + unit);
    gl.bindTexture(gl.TEXTURE_2D, this.textures[id]?.object ?? this.blank);
    gl.bindSampler(unit, sampler);
  }

  // A clear after the picture was shown waits for the next frame. Phones then never have to
  // write a finished picture and its depth to memory and read them back.
  clear(clear) {
    const { gl } = this, { width, height } = this.screen;
    const everything = this.shown && clear.masks === 3 && clear.x <= this.shown.x && clear.y <= this.shown.y &&
      clear.x + clear.width >= this.shown.x + this.shown.width && clear.y + clear.height >= this.shown.y + this.shown.height;
    this.pendingClear = everything ? { ...clear, x: 0, y: 0, width, height } : clear;
    if (everything) {
      gl.invalidateFramebuffer(gl.FRAMEBUFFER, [gl.COLOR_ATTACHMENT0, gl.DEPTH_ATTACHMENT]);
    } else {
      this.applyClear();
    }
  }

  applyClear() {
    const { gl, pendingClear } = this;
    const { x, y, width, height, color, depth, masks } = pendingClear;
    this.pendingClear = null;
    gl.scissor(x, y, width, height);
    const wanted = (masks & 1) !== 0;
    gl.colorMask(wanted, wanted, wanted, true);
    gl.clearColor((color & 0xFF) / 255, (color >> 8 & 0xFF) / 255, (color >> 16 & 0xFF) / 255, 1);
    gl.depthMask((masks & 2) !== 0);
    gl.clearDepth(depth);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    this.restoreState();
  }

  // Draws the box of one texture over all of the current target.
  drawFull(program, box, source, sampler, width, height) {
    const { gl } = this;
    gl.disable(gl.BLEND);
    gl.disable(gl.DEPTH_TEST);
    gl.disable(gl.CULL_FACE);
    gl.colorMask(true, true, true, true);
    gl.viewport(0, 0, width, height);
    gl.scissor(0, 0, width, height);
    gl.useProgram(program.object);
    gl.uniform4f(program.box, ...box);
    gl.activeTexture(gl.TEXTURE0 + WORK_UNIT);
    gl.bindTexture(gl.TEXTURE_2D, source);
    gl.bindSampler(WORK_UNIT, sampler);
    gl.bindVertexArray(this.empty);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    gl.bindSampler(WORK_UNIT, null);
  }

  copyProgram(kind) {
    this.copyPrograms[kind] ??= this.simpleProgram(copyShader(COPY_CODE[kind]));
    return this.copyPrograms[kind];
  }

  copy(id, kind, x, y, width, height, toWidth, toHeight) {
    const { gl, screen } = this, target = this.textures[id];
    if (this.pendingClear) {
      this.applyClear();
    }
    this.shown = null;
    kind &= ~COPY_ONCE;
    if (kind === COPY_COLOR && width === toWidth && height === toHeight) {
      gl.activeTexture(gl.TEXTURE0 + WORK_UNIT);
      gl.bindTexture(gl.TEXTURE_2D, target.object);
      gl.copyTexSubImage2D(gl.TEXTURE_2D, 0, 0, 0, x, y, width, height);
      return;
    }
    gl.bindFramebuffer(gl.FRAMEBUFFER, target.framebuffer);
    const box = [x / screen.width, y / screen.height, width / screen.width, height / screen.height];
    this.drawFull(this.copyProgram(kind), box, screen.color, this.linear, toWidth, toHeight);
    this.restoreState();
  }

  convert(from, to, colors) {
    const { gl } = this, source = this.textures[from], target = this.textures[to];
    this.convertProgram ??= this.simpleProgram(CONVERT_SHADER);
    const { object } = this.convertProgram;
    gl.useProgram(object);
    gl.uniform1i(gl.getUniformLocation(object, 'palette'), WORK_UNIT + 1);
    gl.uniform1i(gl.getUniformLocation(object, 'shift'), colors.length === 16 ? 4 : 0);
    gl.activeTexture(gl.TEXTURE0 + WORK_UNIT + 1);
    gl.bindTexture(gl.TEXTURE_2D, this.palette);
    gl.bindSampler(WORK_UNIT + 1, this.nearest);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, colors.length, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE,
      new Uint8Array(colors.buffer, colors.byteOffset, colors.length * 4));
    gl.bindFramebuffer(gl.FRAMEBUFFER, target.framebuffer);
    this.drawFull(this.convertProgram, [0, 0, 1, 1], source.object, this.nearest, target.width, target.height);
    this.restoreState();
  }

  // Shows the picture. The canvas has its first row at the bottom.
  present(x, y, width, height) {
    const { gl, canvas, screen } = this;
    if (this.pendingClear) {
      this.applyClear();
    }
    this.shown = { x, y, width, height };
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    if (this.black) {
      gl.colorMask(true, true, true, true);
      gl.scissor(0, 0, canvas.width, canvas.height);
      gl.clearColor(0, 0, 0, 1);
      gl.clear(gl.COLOR_BUFFER_BIT);
    } else {
      const box = [x / screen.width, (y + height) / screen.height, width / screen.width, -height / screen.height];
      const exact = width === canvas.width && height === canvas.height;
      this.drawFull(this.copyProgram(COPY_COLOR), box, screen.color, exact ? this.nearest : this.linear,
        canvas.width, canvas.height);
    }
    this.restoreState();
    this.options.onPresent?.();
  }

  // For tests: the picture before it goes to the canvas, top row first.
  readPixels(x = 0, y = 0, width = this.screen.width, height = this.screen.height) {
    const { gl } = this, pixels = new Uint8Array(width * height * 4);
    if (this.pendingClear) {
      this.applyClear();
    }
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.screen.framebuffer);
    gl.readPixels(x, y, width, height, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
    return pixels;
  }

  // The name of the graphics processor, for reports.
  describe() {
    const { gl } = this, info = gl.getExtension('WEBGL_debug_renderer_info');
    return gl.getParameter(info ? info.UNMASKED_RENDERER_WEBGL : gl.RENDERER);
  }

  // After the browser gave the context back. The game sends everything else again.
  restore() {
    this.convertProgram = null;
    this.screen = null;
    this.setup();
    this.game?.gpu_forget();
    this.keys.forEach((words, id) => { this.pipelines[id] = this.program(words); });
  }
}
