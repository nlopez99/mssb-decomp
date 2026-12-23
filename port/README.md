# WebAssembly port

This folder builds the game for web browsers. It compiles the C sources of this repository straight to WebAssembly and replaces the console's system libraries with small ones for the browser. There is no emulator in between, which leaves enough speed for cheap phones and old laptops.

You need your own disc image, as for the rest of this repository. The page reads it in the browser and never sends it anywhere.

## Status

The main program and all three modules are complete, with graphics, sound, music, movies, memory cards, four controllers, rumble and buttons on the screen for phones.

**The port has not met the real disc yet.** It was developed without one. The [tests](#tests) use a made-up disc with the file layout of the original, simple boxes as players and beeps as sounds. With it, every line of the main menu can be played: Exhibition, Challenge Mode, Toy Field, the seven minigames and Practice, in every stadium and with up to four players. The port does the same as the [original machine code](#against-the-original-machine-code), frame by frame. Real pictures, models and sounds will still show faults that this disc cannot. The port has not run on a real phone or with a real gamepad either.

## Build and play

Install Python 3, [Ninja](https://ninja-build.org/) and LLVM 18 with Clang, LLD and the development headers:

```sh
sudo apt install clang-18 lld-18 llvm-18-dev ninja-build   # Ubuntu
brew install llvm@18 ninja                                 # macOS, which nobody has tried yet
```

Then run these commands from the repository root and open <http://localhost:8000>.

```sh
python3 port/build.py
python3 -m http.server --directory build/port/web 8000
```

Choose an `.iso` or `.gcm` image of the USA Rev 0 version. If yours has another format, take `build/GYQE01/GYQE01.iso` from [`build_disc.py`](../README.md#from-a-full-disc) or convert it with Dolphin.

The folder `build/port/web` is a complete site of 1.2 MB when compressed. Any web server can host it, without special headers. Browsers need WebGL 2 and WebAssembly SIMD: Chrome 91, Firefox 89, Safari 16.4 or newer.

If LLVM is somewhere else, set `LLVM_BIN` to the folder of its programs. On Windows, use WSL, because LLVM does not load compiler passes there.

## How it works

| Folder | Contents |
| --- | --- |
| `pass` | A compiler pass that gives the game's code the console's memory and arithmetic |
| `src/guest` | Replacements for the parts of the console's libraries that touched hardware. Compiled like the game |
| `src/host` | The graphics processor, the sound mixer and other work that needs speed. Ordinary WebAssembly |
| `src/original` | An interpreter for the original compiler's code, only for [comparing](#against-the-original-machine-code) |
| `web` | The page: disc, screen, speakers, controllers, storage |
| `tools` | Build steps, and checks that the original build stays the same |
| `tests` | Tests, the made-up disc and the speed measurement |

`port/build.py` and `port/sources.py` list what goes in. Changes to the game's own sources keep the original compiler's output unchanged, which `python3 port/tools/check_matching.py` verifies without game files.

### Memory

The game was written for a big-endian processor. Its files, unions and pointer casts all depend on that, while WebAssembly is little-endian. Converting every file format would mean finding every one, and swapping bytes at every access would cost speed.

The port turns the memory around instead. The byte with guest address `A` is at WebAssembly address `0x400FFFF - A`, so a big-endian number is a little-endian number when seen from the other side. The pass [GuestMemory.cpp](pass/GuestMemory.cpp) rewrites the addresses after optimization. One XOR per pointer remains, and no byte is ever swapped. Files from the disc and saved games work unchanged.

Code in `src/host` sees the same memory from the outside, see [host.h](include/host.h).

The game's variables keep their console addresses, minus `0x80000000`. Some code reads past the end of one variable into the next, so their order matters. The addresses come from the [symbol tables](../docs/symbols.md) through [addresses.py](tools/addresses.py). For the main program, a memory dump from Dolphin therefore has the same variables at the same places. The three modules follow behind it, because the port links them all at once.

| Guest address | Contents |
| --- | --- |
| `0x00000000` | The stack, 256 KB |
| `0x00040000` | The port's own data, texts and tables of the libraries |
| `0x000E6340` | Variables of the main program |
| `0x003CD320` | Variables of the modules: `challenge`, `menus`, `game` |
| `0x0080BF60` | The game's heaps, 24 MB |
| behind them | The console's 16 MB of auxiliary memory, graphics and sound buffers |

The whole game takes 64 MB, which never grows.

### Two compilers

Clang reads C more strictly than the original compiler. The build and the pass settle the differences:

- **Function types** — WebAssembly checks them at every call, but the game's files sometimes disagree about them. [check_calls.py](tools/check_calls.py) compares all files before linking. Calls through pointers use one common form that stands for the console's registers.
- **Small integers** — The original compiler cut them to size on both sides of a call. Clang trusts the other side.
- **Arithmetic** — Division by zero, large shifts and conversions of large numbers give the console's results.
- **Evaluation order** — The original compiler evaluates operands from right to left. Four expressions depended on it and now spell it out.
- **Variables that are never set** — They start with zero, up to a size of 2 KB. On the console they have what earlier code left in registers and on the stack. This decides something in three functions, and there the port has its own starting values: `unsure_FillRosterPositions`, `fn_80054910` and `fn_3_57BB4`. The last one sends the computer's fielders in Toy Field to where leftovers of other functions point, so the port keeps track of these.
- **Assembly** — PowerPC assembly has C versions, for instance in [matrix.c](src/guest/matrix.c).

The linker optimizes across all files, so the many small functions disappear into their callers.

### Console services

The console ran several threads and waited for hardware. The port has [one thread and no waiting](src/guest/os.c): the page asks for a frame, the game's main loop runs once, and events such as finished disc reads are delivered at fixed points. The same start time and inputs always produce the same game.

- **Disc** — A worker reads and unpacks whole files while the game goes on. The original read 32 KB at a time.
- **Memory card** — The original card library works on an image like Dolphin's `.raw` files. The browser stores it.
- **Movies** — The original decoder does one step per frame.

### Graphics

The original graphics library still writes the console's commands. The pass turns these writes into appends to a buffer, and `src/host` translates them once per frame:

1. [commands.c](src/host/commands.c) reads the commands and keeps the registers.
2. [vertices.c](src/host/vertices.c) turns primitives into triangles. Small ones are transformed right there and join into few draws. Display lists stay in the graphics processor's memory, without duplicate vertices.
3. [textures.c](src/host/textures.c) decodes textures once and notices when the game changes them.
4. [state.c](src/host/state.c) reduces the registers to what affects the picture, so that few shaders are needed.
5. [renderer.js](web/renderer.js) plays the result back with WebGL 2, normally in a worker. [shaders.js](web/shaders.js) writes shaders that contain only what each setting uses.

Shaders compile in the background. A new effect may be missing for up to 20 frames, but the game does not stop. The browser remembers the shaders of earlier games and prepares them at the start.

### Sound

The original sound library [MusyX](../src/Musyx) produces its command lists as on the console. Only its reverb has a [faster version](src/host/reverb.c) with the same results. [mixer.c](src/host/mixer.c) does the work of the console's sound processor. The browser's audio thread plays the result and adjusts its speed slightly to the game's clock.

### Slow devices

The game always runs at 59.94 frames per second. If the device cannot draw that many, [pace.js](web/pace.js) leaves out drawing, not game logic. If only the graphics processor is too slow, it lowers the resolution step by step and keeps the best setting. Players can also choose a resolution themselves.

## Online play

Two computers can play one match if both run the game with the same inputs. Those of the other player always arrive late. So each computer guesses them, and after a wrong guess the game goes back a few frames and runs them again.

`python3 port/build.py online` adds a build that can do this, `online.wasm`, and [online.js](web/online.js) runs it. The connection between the computers is not part of the port, and the page itself only plays on one computer.

```js
const game = new OnlineGame({ module, unpacker, file, canvas, card, clock, scale }, { sound, rumble, cardWritten, log });
await game.start();
const core = timelineCore(game);
core.save(0);
core.step(0, mine, guess, false); // the controllers of both players, 64 bits each
core.load(0);                     // the guess was wrong
core.step(0, mine, theirs, true); // the same frame again, without a picture
core.confirm(1);                  // frame 0 is final, so its sound can be played
core.checksum(0);                 // has to be the same on both computers
```

- **States** — In this build, everything that writes to the game's memory also marks the page of 1 KB. A state consists of the pages that have changed since the one before. The game can go back up to eight frames, and all of it takes 110 MB.
- **Graphics** — Textures and models that the port has prepared are not part of the state. The port notices by itself what has changed. Frames that run again are not drawn, unless the game copies the picture for later.
- **Disc** — A file arrives a fixed number of frames after the game asks for it, however fast the computer is. If it is not there by then, the game waits. A piece of music has more time, up to 18 frames, because the game loads it in advance.
- **Sound and memory card** — Sound waits until its frame is final. What the game writes to the card can be undone until then.
- **Restart** — When the game wants to restart, it does so 16 frames later. By then it is certain that this was no wrong guess.
- **Start** — Both computers need the same disc, the same memory card and the same clock.
- **Different processors** — WebAssembly calculates the same everywhere, with two exceptions. Results that do not exist, like 0 / 0, can have either sign. The game stores such numbers, but nothing depends on the sign, so the checksum ignores it. And on 32-bit ARM, which many cheap phones use, vector instructions round tiny numbers to zero. So only functions in `src/host` calculate with vectors. This build notices such a processor at the start and then does without them wherever the rounding could change the game. With this, the game took 10 % longer on the server that ran the measurements.

In the match from the next section, with two players, a wrong guess every tenth frame and two frames to repeat:

| | Median | 95 % below | 99 % below | Later than 1/60 s |
| --- | --- | --- | --- | --- |
| Going back and running two frames again | 1.4 ms | 2.1 ms | 2.7 ms | 0 of 137 |
| The same and the next frame with its picture | 2.4 ms | 3.7 ms | 4.2 ms | 0 of 137 |
| The same, processor slowed down 4 times | 10.0 ms | 18.6 ms | 19.7 ms | 13 of 137 |

Each number is the middle one of three runs. [recovery.mjs](tests/recovery.mjs) measures this, with `--slower 4` for a slow processor and `--alone` for the game without a browser. [online.test.mjs](tests/online.test.mjs) plays matches from the view of both players, with late inputs, and compares them with a match in which nobody had to guess: all of the memory, the sound, the card and the pictures. On emulated ARM processors with 32 and 64 bits, eight games with 34,000 frames had the same checksum as on the server in every frame. Real phones and a real connection have not been tried yet.

## Speed

A match between computer players, with models as large as the real ones, in Chromium on a server processor:

| | Median | 95 % below | 99 % below | Later than 1/60 s |
| --- | --- | --- | --- | --- |
| Full speed | 1.1 ms | 2.0 ms | 3.0 ms | 0 of 900 |
| Processor slowed down 6 times | 7.7 ms | 14.1 ms | 19.2 ms | 12 of 900 |

Each number is the middle one of three runs. These times include the game, the sound and all WebGL calls, but not the work of the graphics processor. The server has no graphics processor, so the browser draws on the same processor, which takes time away from the game. One frame has 89 draw calls, 17,000 triangles and 234 KB of new data. Measure it yourself with `node port/tests/speed.mjs`, or with `--slower 6` for a slow processor. The button on the left below the picture shows the numbers of a running game.

## Tests

The tests need no game files. They use Node 22, and Playwright with Chromium for everything visible. Without Playwright those are skipped.

```sh
python3 port/build.py tests
node --test --test-timeout=200000 port/tests/*.test.mjs
```

[fake-disc.js](tests/fake-disc.js) makes the disc from the game's own tables, so that every file the game asks for exists. The files have the original formats with made-up contents. [modes.test.mjs](tests/modes.test.mjs) plays all modes with it.

To see whether a change makes the game faster, compare two builds with [builds.mjs](tests/builds.mjs). It is more exact than the measurement in a browser.

If you change a source file outside this folder, also run `python3 port/tools/check_matching.py`. It compiles the file with the original compiler before and after your change.

### Against the original machine code

The original compiler turns this repository into the machine code that ran on the console, so the port can be compared with the original without having it. The target `compare` links that code into the port, together with [an interpreter](src/original/powerpc.c). Every function of the game then has a switch between both versions, and they work on the same memory.

```sh
python3 port/build.py && python3 port/build.py compare
node port/tests/compare.mjs                 # a match
node port/tests/compare.mjs --seed 3        # random buttons, for the menus
node port/tests/compare.mjs --minigame 5    # one of the seven minigames
node port/tests/compare.mjs --mode challenge --seed 6
node port/tests/compare.mjs --mode toy-field --seed 1 --players 4
node port/tests/calls.mjs
```

- [compare.mjs](tests/compare.mjs) plays with both versions. After every frame it compares all of the game's memory and the graphics commands. The start of the file lists the options for all modes, stadiums and numbers of players. With `--leftovers`, the original plays against itself instead and finds random numbers in unused registers and on the stack. This shows which functions depend on them.
- [calls.mjs](tests/calls.mjs) calls every function on its own with made-up arguments. This also reaches code that a game rarely uses, and the program `challenge`. That one is a developers' tool that the game never starts. Challenge Mode itself is in the programs `menus` and `game`.

Both name the function that is responsible for a difference. When playing, only these differ, and none of them matters:

- The last digit of some numbers, in `fn_3_595C4` and `fn_800BF2A8`. See [below](#known-differences-from-the-console).
- Unused bits that the original fills with leftovers, in color palettes (`fn_80033B58`, `fn_80033CC8` and others) and in `fn_3_13C7BC`.
- The light on models that are flattened to nothing, in `DOVARender`.
- The number of the catcher in Toy Field, in `fn_3_7A154`. There is none, and nothing reads the number.
- How long a switch in the options before a match takes, in `fn_80054910`. The port has its own starting value there, see [above](#two-compilers).

`--leftovers` reports the three functions with their own starting values, and also `fn_80036134`, `fn_2_76650`, `fn_3_7AB78`, `fn_3_B99E4` and `fn_3_F66C8`. The first of these only misses something in the made-up pictures. The others leave a value unset that is never used, or that is right when it is zero.

Most of what `calls.mjs` reports is as made up as its arguments: for team number 57, both versions read whatever lies behind the table. A report counts if the same values can occur in the game. If it says "bad address", the original itself used an empty pointer, and the console would have crashed there.

What `src/guest` and `src/host` replace has no counterpart here: the graphics processor, the sound mixer and the system.

## Known differences from the console

- The console multiplied and added in one step without rounding in between. WebAssembly rounds twice, so the last digit of a position or an angle can differ, and after a while a match can take another course than on a console. Two copies of the port always agree. Imitating the console here would cost 15 to 37 % more processor time.
- Loading takes less time, so animations on loading screens are shorter.
- After some errors, the original stops in an endless loop. So does the port.
