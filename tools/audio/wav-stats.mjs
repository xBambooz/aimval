// Peak, clipped sample count and duration of PCM16 or float32 WAV files.
//   node tools/audio/wav-stats.mjs <file.wav>...
import fs from 'node:fs';

for (const file of process.argv.slice(2)) {
  const bytes = fs.readFileSync(file);
  let offset = 12;
  let format;
  let data;
  while (offset + 8 <= bytes.length) {
    const id = bytes.toString('ascii', offset, offset + 4);
    const size = bytes.readUInt32LE(offset + 4);
    if (id === 'fmt ') {
      format = { tag: bytes.readUInt16LE(offset + 8), channels: bytes.readUInt16LE(offset + 10),
        rate: bytes.readUInt32LE(offset + 12), bits: bytes.readUInt16LE(offset + 22) };
    }
    if (id === 'data') { data = bytes.subarray(offset + 8, offset + 8 + Math.min(size, bytes.length - offset - 8)); break; }
    offset += 8 + size + (size & 1);
  }
  if (!format || !data) { console.log(`${file}: not a WAV`); continue; }
  const isFloat = format.tag === 3 || format.bits === 32;
  const width = format.bits / 8;
  const count = Math.floor(data.length / width);
  let peak = 0;
  let clipped = 0;
  let sum = 0;
  let nearClip = 0;
  for (let i = 0; i < count; i++) {
    const value = isFloat ? data.readFloatLE(i * 4) : data.readInt16LE(i * 2) / 32768;
    const magnitude = Math.abs(value);
    if (magnitude > peak) peak = magnitude;
    if (magnitude >= (isFloat ? 1 : 32767 / 32768)) clipped++;
    if (magnitude >= 0.9) nearClip++;
    sum += value * value;
  }
  const seconds = count / format.channels / format.rate;
  console.log(JSON.stringify({ file, seconds: +seconds.toFixed(2), channels: format.channels, rate: format.rate,
    format: isFloat ? 'float32' : 'pcm16', peak: +peak.toFixed(6), clipped, over09: nearClip,
    rms: +Math.sqrt(sum / count).toFixed(6), samples: count }));
}
