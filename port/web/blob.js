// Reads parts of a file at once, without letting other work go on in between.
export function blobReader(blob) {
  if (typeof FileReaderSync !== 'undefined') {
    const reader = new FileReaderSync();
    return (offset, length) => new Uint8Array(reader.readAsArrayBuffer(blob.slice(offset, offset + length)));
  }
  // Only workers have the function above. A page can still make an old-fashioned request, which
  // delivers text with one character per byte.
  return (offset, length) => {
    const url = URL.createObjectURL(blob.slice(offset, offset + length));
    try {
      const request = new XMLHttpRequest();
      request.open('GET', url, false);
      request.overrideMimeType('text/plain; charset=x-user-defined');
      request.send();
      return Uint8Array.from(request.responseText, (character) => character.charCodeAt(0));
    } finally {
      URL.revokeObjectURL(url);
    }
  };
}
