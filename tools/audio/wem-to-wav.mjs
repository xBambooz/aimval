// Converts a wem to a PCM16 wav without hard clipping. vgmstream mixes to PCM16 and clips any
// decoded sample above full scale, which leaves flat topped peaks in some footstep and impact
// clips. This decodes to float (-W 4), and when the peak is above 1 it scales the whole clip so
// the peak lands at 0.999. Clips that stay at or under full scale are written unchanged.
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

export function readFloatWave(bytes) {
  let offset = 12;
  let format;
  let data;
  while (offset + 8 <= bytes.length) {
    const id = bytes.toString('ascii', offset, offset + 4);
    const size = bytes.readUInt32LE(offset + 4);
    if (id === 'fmt ') {
      format = { channels: bytes.readUInt16LE(offset + 10), rate: bytes.readUInt32LE(offset + 12),
        bits: bytes.readUInt16LE(offset + 22) };
    } else if (id === 'data') {
      data = bytes.subarray(offset + 8, offset + 8 + Math.min(size, bytes.length - offset - 8));
      break;
    }
    offset += 8 + size + (size & 1);
  }
  if (!format || !data || format.bits !== 32) throw new Error('expected a float32 wav');
  const samples = new Float32Array(data.length >> 2);
  for (let i = 0; i < samples.length; i++) samples[i] = data.readFloatLE(i * 4);
  return { ...format, samples };
}

export function writePcm16Wave(file, { channels, rate, samples }, gain) {
  const out = Buffer.alloc(44 + samples.length * 2);
  out.write('RIFF', 0, 'ascii');
  out.writeUInt32LE(36 + samples.length * 2, 4);
  out.write('WAVEfmt ', 8, 'ascii');
  out.writeUInt32LE(16, 16);
  out.writeUInt16LE(1, 20);
  out.writeUInt16LE(channels, 22);
  out.writeUInt32LE(rate, 24);
  out.writeUInt32LE(rate * channels * 2, 28);
  out.writeUInt16LE(channels * 2, 32);
  out.writeUInt16LE(16, 34);
  out.write('data', 36, 'ascii');
  out.writeUInt32LE(samples.length * 2, 40);
  for (let i = 0; i < samples.length; i++) {
    const value = Math.round(samples[i] * gain * 32768);
    out.writeInt16LE(Math.max(-32768, Math.min(32767, value)), 44 + i * 2);
  }
  fs.writeFileSync(file, out);
}

// Returns the gain applied: 1 for a clip that fits, below 1 when the float decode peaked above 1.
export function convertWem(vgm, wem, target) {
  const temp = path.join(os.tmpdir(), `wem-to-wav-${process.pid}-${path.basename(wem)}.wav`);
  try {
    execFileSync(vgm, ['-W', '4', '-o', temp, wem], { stdio: 'ignore' });
    const wave = readFloatWave(fs.readFileSync(temp));
    let peak = 0;
    for (const value of wave.samples) peak = Math.max(peak, Math.abs(value));
    const gain = peak > 1 ? 0.999 / peak : 1;
    writePcm16Wave(target, wave, gain);
    return gain;
  } finally {
    fs.rmSync(temp, { force: true });
  }
}
