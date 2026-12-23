// Looks into a WebAssembly file: which functions calculate with vectors of four numbers?
export function vectorCalculations(file) {
  let at = 8;
  const name = (length) => Buffer.from(file.subarray(at, at += length)).toString();
  const number = () => { // also skips signed ones and those with 64 bits
    let value = 0;
    for (let shift = 0; ; shift += 7) {
      const byte = file[at++];
      value += (byte & 0x7F) * 2 ** shift;
      if (byte < 0x80) {
        return value;
      }
    }
  };
  const numbers = (count) => {
    for (let i = 0; i < count; i++) {
      number();
    }
  };

  // Moves on to the next instruction and returns true if this one calculates.
  const instruction = () => {
    const code = file[at++];
    if (code === 0xFD) { // vectors
      const kind = number();
      if (kind <= 11 || kind === 92 || kind === 93) {
        numbers(2); // where in memory
      } else if (kind === 12 || kind === 13) {
        at += 16;
      } else if (kind >= 21 && kind <= 34) {
        at++; // which lane
      } else if (kind >= 84 && kind <= 91) {
        numbers(2);
        at++;
      }
      // Comparing, rounding, and from the square root to the larger of two numbers.
      return kind >= 65 && kind <= 70 || kind >= 103 && kind <= 106 || kind >= 227 && kind <= 235;
    }
    if (code === 0xFC) {
      const kind = number();
      numbers(kind < 8 ? 0 : [8, 10, 12, 14].includes(kind) ? 2 : 1);
    } else if (code === 0x0E) {
      numbers(number() + 1);
    } else if (code === 0x1C) {
      at += number();
    } else if (code === 0x43 || code === 0x44) {
      at += code === 0x43 ? 4 : 8;
    } else if (code === 0x11 || code >= 0x28 && code <= 0x3E) {
      numbers(2);
    } else if (code >= 0x02 && code <= 0x04 || code >= 0x0C && code <= 0x10 && code !== 0x0F || code >= 0x20 && code <= 0x26 ||
               code >= 0x3F && code <= 0x42 || code === 0xD0 || code === 0xD2) {
      number();
    }
    return false;
  };

  const names = new Map(), found = new Set();
  let imports = 0;
  while (at < file.length) {
    const section = file[at++], size = number(), end = at + size;
    if (section === 2) {
      for (let left = number(); left; left--) {
        name(number());
        name(number());
        const kind = file[at++];
        imports += kind === 0;
        if (kind === 0) {
          number();
        } else if (kind === 3) {
          at += 2;
        } else {
          at += kind === 1; // a table has a type, too
          numbers(file[at++] & 1 ? 2 : 1);
        }
      }
    } else if (section === 10) {
      for (let left = number(), index = imports; left; left--, index++) {
        const size = number(), last = at + size;
        for (let groups = number(); groups; groups--) {
          number();
          at++;
        }
        while (at < last) {
          if (instruction()) {
            found.add(index);
          }
        }
        if (at !== last) {
          throw new Error(`cannot read function ${index}`);
        }
      }
    } else if (section === 0 && name(number()) === 'name') {
      while (at < end) {
        const part = file[at++], size = number(), last = at + size;
        for (let left = part === 1 ? number() : 0; left; left--) {
          names.set(number(), name(number()));
        }
        at = last;
      }
    }
    at = end;
  }
  return new Set([...found].map((index) => names.get(index) ?? `function ${index}`));
}
