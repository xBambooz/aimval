#!/usr/bin/env node
// Draws the sim hit shapes over dumped client frames.
//
// AIMVAL_FRAME_DUMP plus AIMVAL_TEST_SHAPE_DUMP writes frame_NNNNN.png and frame_NNNNN.json for
// the observer client. This script projects the recorded shapes with the recorded camera and saves
// 1280 px crops beside the raw frames.
//
//   node tools/render/overlay-hit-shapes.mjs <frames-dir> <out-dir> [--pick 3] [--near 3..10]
//
// Plain Node only: the PNG decoder and encoder use node:zlib.
import { existsSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import path from "node:path";
import { deflateSync, inflateSync } from "node:zlib";

function fail(message) {
    throw Error(message);
}

function paeth(a, b, c) {
    const p = a + b - c;
    const pa = Math.abs(p - a);
    const pb = Math.abs(p - b);
    const pc = Math.abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

function decodePng(file) {
    const bytes = readFileSync(file);
    if (bytes.length < 8 || bytes.readUInt32BE(0) !== 0x89504e47
        || bytes.readUInt32BE(4) !== 0x0d0a1a0a) {
        fail("Not a PNG: " + file);
    }
    let offset = 8;
    let header = null;
    let palette = null;
    const data = [];
    while (offset + 8 <= bytes.length) {
        const length = bytes.readUInt32BE(offset);
        const type = bytes.toString("ascii", offset + 4, offset + 8);
        const body = bytes.subarray(offset + 8, offset + 8 + length);
        if (type === "IHDR") {
            header = { width: body.readUInt32BE(0), height: body.readUInt32BE(4), depth: body[8],
                colorType: body[9], interlace: body[12] };
        } else if (type === "PLTE") {
            palette = body;
        } else if (type === "IDAT") {
            data.push(body);
        } else if (type === "IEND") {
            break;
        }
        offset += 12 + length;
    }
    if (!header) fail("PNG has no IHDR: " + file);
    if (header.depth !== 8 || header.interlace !== 0) fail("Unsupported PNG: " + file);
    const channels = { 0: 1, 2: 3, 3: 1, 4: 2, 6: 4 }[header.colorType];
    if (!channels) fail("Unsupported PNG color type: " + file);
    const { width, height } = header;
    const raw = inflateSync(Buffer.concat(data));
    const stride = width * channels;
    const pixels = Buffer.alloc(height * stride);
    for (let y = 0; y < height; y += 1) {
        const filter = raw[y * (stride + 1)];
        const source = raw.subarray(y * (stride + 1) + 1, (y + 1) * (stride + 1));
        const row = y * stride;
        const previous = row - stride;
        for (let x = 0; x < stride; x += 1) {
            const left = x >= channels ? pixels[row + x - channels] : 0;
            const up = y > 0 ? pixels[previous + x] : 0;
            const upLeft = y > 0 && x >= channels ? pixels[previous + x - channels] : 0;
            let value = source[x];
            if (filter === 1) value += left;
            else if (filter === 2) value += up;
            else if (filter === 3) value += (left + up) >> 1;
            else if (filter === 4) value += paeth(left, up, upLeft);
            else if (filter !== 0) fail("Unknown PNG filter in " + file);
            pixels[row + x] = value & 0xff;
        }
    }
    const rgba = Buffer.alloc(width * height * 4);
    for (let i = 0; i < width * height; i += 1) {
        const source = i * channels;
        let r;
        let g;
        let b;
        if (channels === 1) {
            r = g = b = palette ? palette[pixels[source] * 3] : pixels[source];
            if (palette) g = palette[pixels[source] * 3 + 1];
            if (palette) b = palette[pixels[source] * 3 + 2];
        } else if (channels === 2) {
            r = g = b = pixels[source];
        } else {
            r = pixels[source];
            g = pixels[source + 1];
            b = pixels[source + 2];
        }
        rgba[i * 4] = r;
        rgba[i * 4 + 1] = g;
        rgba[i * 4 + 2] = b;
        rgba[i * 4 + 3] = 255;
    }
    return { width, height, rgba };
}

function crc32(buffer) {
    let c = 0xffffffff;
    for (let i = 0; i < buffer.length; i += 1) {
        c ^= buffer[i];
        for (let k = 0; k < 8; k += 1) c = (c >>> 1) ^ (c & 1 ? 0xedb88320 : 0);
    }
    return (c ^ 0xffffffff) >>> 0;
}

function chunk(type, data) {
    const length = Buffer.alloc(4);
    length.writeUInt32BE(data.length, 0);
    const typeBuffer = Buffer.from(type, "ascii");
    const crc = Buffer.alloc(4);
    crc.writeUInt32BE(crc32(Buffer.concat([typeBuffer, data])), 0);
    return Buffer.concat([length, typeBuffer, data, crc]);
}

function encodePng(image) {
    const header = Buffer.alloc(13);
    header.writeUInt32BE(image.width, 0);
    header.writeUInt32BE(image.height, 4);
    header[8] = 8;
    header[9] = 6;
    const raw = Buffer.alloc((image.width * 4 + 1) * image.height);
    for (let y = 0; y < image.height; y += 1) {
        const row = y * (image.width * 4 + 1);
        raw[row] = 0;
        image.rgba.copy(raw, row + 1, y * image.width * 4, (y + 1) * image.width * 4);
    }
    return Buffer.concat([
        Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]),
        chunk("IHDR", header),
        chunk("IDAT", deflateSync(raw, { level: 6 })),
        chunk("IEND", Buffer.alloc(0)),
    ]);
}

function crop(image, left, top, width, height) {
    const out = { width, height, rgba: Buffer.alloc(width * height * 4) };
    for (let y = 0; y < height; y += 1) {
        const source = ((top + y) * image.width + left) * 4;
        image.rgba.copy(out.rgba, y * width * 4, source, source + width * 4);
    }
    return out;
}

function line(image, x0, y0, x1, y1, color) {
    const dx = x1 - x0;
    const dy = y1 - y0;
    const steps = Math.max(1, Math.ceil(Math.max(Math.abs(dx), Math.abs(dy))));
    for (let i = 0; i <= steps; i += 1) {
        const x = Math.round(x0 + (dx * i) / steps);
        const y = Math.round(y0 + (dy * i) / steps);
        for (let oy = -1; oy <= 1; oy += 1) {
            for (let ox = -1; ox <= 1; ox += 1) {
                const px = x + ox;
                const py = y + oy;
                if (px < 0 || py < 0 || px >= image.width || py >= image.height) continue;
                const at = (py * image.width + px) * 4;
                image.rgba[at] = color[0];
                image.rgba[at + 1] = color[1];
                image.rgba[at + 2] = color[2];
                image.rgba[at + 3] = 255;
            }
        }
    }
}

function rotate(q, v) {
    const [w, x, y, z] = q;
    const tx = 2 * (y * v[2] - z * v[1]);
    const ty = 2 * (z * v[0] - x * v[2]);
    const tz = 2 * (x * v[1] - y * v[0]);
    return [v[0] + w * tx + (y * tz - z * ty), v[1] + w * ty + (z * tx - x * tz),
        v[2] + w * tz + (x * ty - y * tx)];
}

function cross(a, b) {
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0]];
}

function normalize(v) {
    const length = Math.hypot(v[0], v[1], v[2]);
    return length > 1e-9 ? [v[0] / length, v[1] / length, v[2] / length] : [0, 1, 0];
}

function projector(frame) {
    const { eye, yaw, pitch, fov } = frame;
    const forward = [-Math.sin(yaw) * Math.cos(pitch), Math.sin(pitch),
        -Math.cos(yaw) * Math.cos(pitch)];
    const z = normalize([-forward[0], -forward[1], -forward[2]]);
    const x = normalize(cross([0, 1, 0], z));
    const y = cross(z, x);
    const view = [
        [x[0], y[0], z[0], 0],
        [x[1], y[1], z[1], 0],
        [x[2], y[2], z[2], 0],
        [-x[0] * eye[0] - x[1] * eye[1] - x[2] * eye[2],
            -y[0] * eye[0] - y[1] * eye[1] - y[2] * eye[2],
            -z[0] * eye[0] - z[1] * eye[1] - z[2] * eye[2], 1],
    ];
    const aspect = frame.width / frame.height;
    const yScale = 1 / (Math.tan((fov * Math.PI) / 360) * (9 / 16));
    const xScale = yScale / aspect;
    const zn = 0.1;
    const zf = 200;
    const project = (point) => {
        const vx = point[0] * view[0][0] + point[1] * view[1][0] + point[2] * view[2][0]
            + view[3][0];
        const vy = point[0] * view[0][1] + point[1] * view[1][1] + point[2] * view[2][1]
            + view[3][1];
        const vz = point[0] * view[0][2] + point[1] * view[1][2] + point[2] * view[2][2]
            + view[3][2];
        const w = -vz;
        if (w <= 0.01) return null;
        const cx = (vx * xScale) / w;
        const cy = (vy * yScale) / w;
        return [(cx * 0.5 + 0.5) * frame.width, (0.5 - cy * 0.5) * frame.height];
    };
    return project;
}

function circle(project, center, u, v, radius, segments = 28) {
    const points = [];
    for (let i = 0; i <= segments; i += 1) {
        const a = (i / segments) * Math.PI * 2;
        const point = [
            center[0] + (u[0] * Math.cos(a) + v[0] * Math.sin(a)) * radius,
            center[1] + (u[1] * Math.cos(a) + v[1] * Math.sin(a)) * radius,
            center[2] + (u[2] * Math.cos(a) + v[2] * Math.sin(a)) * radius,
        ];
        const p = project(point);
        if (p) points.push(p);
    }
    return points;
}

function drawCircle(image, project, center, u, v, radius, color) {
    const points = circle(project, center, u, v, radius);
    for (let i = 1; i < points.length; i += 1) {
        line(image, points[i - 1][0], points[i - 1][1], points[i][0], points[i][1], color);
    }
}

function drawShape(image, project, shape) {
    const color = shape.zone === 0 ? [255, 150, 40] : shape.zone === 2 ? [110, 220, 255]
        : [240, 70, 70];
    const axis = normalize(rotate(shape.rotation, [0, 1, 0]));
    const u = normalize(cross(axis, Math.abs(axis[1]) > 0.9 ? [1, 0, 0] : [0, 1, 0]));
    const v = normalize(cross(axis, u));
    if (shape.kind === 0) {
        drawCircle(image, project, shape.center, u, v, shape.radius, color);
        drawCircle(image, project, shape.center, axis, u, shape.radius, color);
        drawCircle(image, project, shape.center, axis, v, shape.radius, color);
        return;
    }
    if (shape.kind === 1) {
        const half = shape.halfLength;
        const top = [shape.center[0] + axis[0] * half, shape.center[1] + axis[1] * half,
            shape.center[2] + axis[2] * half];
        const bottom = [shape.center[0] - axis[0] * half, shape.center[1] - axis[1] * half,
            shape.center[2] - axis[2] * half];
        drawCircle(image, project, top, u, v, shape.radius, color);
        drawCircle(image, project, bottom, u, v, shape.radius, color);
        for (let i = 0; i < 4; i += 1) {
            const a = (i / 4) * Math.PI * 2;
            const rim = [
                (u[0] * Math.cos(a) + v[0] * Math.sin(a)) * shape.radius,
                (u[1] * Math.cos(a) + v[1] * Math.sin(a)) * shape.radius,
                (u[2] * Math.cos(a) + v[2] * Math.sin(a)) * shape.radius,
            ];
            const a0 = project([bottom[0] + rim[0], bottom[1] + rim[1], bottom[2] + rim[2]]);
            const a1 = project([top[0] + rim[0], top[1] + rim[1], top[2] + rim[2]]);
            if (a0 && a1) line(image, a0[0], a0[1], a1[0], a1[1], color);
        }
        return;
    }
    const corners = [];
    for (let i = 0; i < 8; i += 1) {
        const local = [
            (i & 1 ? 1 : -1) * shape.half[0],
            (i & 2 ? 1 : -1) * shape.half[1],
            (i & 4 ? 1 : -1) * shape.half[2],
        ];
        const rotated = rotate(shape.rotation, local);
        corners.push(project([shape.center[0] + rotated[0], shape.center[1] + rotated[1],
            shape.center[2] + rotated[2]]));
    }
    const edges = [[0, 1], [0, 2], [0, 4], [1, 3], [1, 5], [2, 3], [2, 6], [3, 7],
        [4, 5], [4, 6], [5, 7], [6, 7]];
    for (const [a, b] of edges) {
        if (corners[a] && corners[b]) {
            line(image, corners[a][0], corners[a][1], corners[b][0], corners[b][1], color);
        }
    }
}

function parseArgs() {
    const args = process.argv.slice(2);
    if (args.length < 2) fail("usage: overlay-hit-shapes.mjs <frames-dir> <out-dir> [--pick N]");
    const options = { frames: path.resolve(args[0]), out: path.resolve(args[1]), pick: 3,
        maxRange: 10, static: false, only: [] };
    for (let i = 2; i < args.length; i += 1) {
        if (args[i] === "--pick") options.pick = Math.max(1, Number(args[++i]));
        else if (args[i] === "--near") options.maxRange = Number(args[++i]);
        else if (args[i] === "--static") options.static = true;
        else if (args[i] === "--only") options.only = args[++i].split(",").map((n) => n.trim());
        else fail("unknown option " + args[i]);
    }
    return options;
}

const options = parseArgs();
if (!existsSync(options.frames)) fail("No frames folder: " + options.frames);
mkdirSync(options.out, { recursive: true });

const entries = readdirSync(options.frames).filter((name) => name.endsWith(".png")).sort()
    .map((name) => ({ name, file: path.join(options.frames, name),
        meta: path.join(options.frames, name.replace(/\.png$/, ".json")) }))
    .filter((entry) => existsSync(entry.meta));
if (!entries.length) fail("No frame PNG and JSON pairs in " + options.frames);

const frames = entries.map((entry) => {
    const meta = JSON.parse(readFileSync(entry.meta, "utf8"));
    const hitShapes = (options.static ? meta.static : meta.shapes) ?? meta.shapes;
    const center = hitShapes.reduce((sum, shape) => [sum[0] + shape.center[0],
        sum[1] + shape.center[1], sum[2] + shape.center[2]], [0, 0, 0])
        .map((value) => value / hitShapes.length);
    const distance = Math.hypot(center[0] - meta.eye[0], center[1] - meta.eye[1],
        center[2] - meta.eye[2]);
    const project = projector(meta);
    const projected = hitShapes.map((shape) => project(shape.center)).filter(Boolean);
    const inside = hitShapes.every((shape) => {
        const p = project(shape.center);
        return p && p[0] >= 8 && p[0] < meta.width - 8 && p[1] >= 8
            && p[1] < meta.height - 8;
    });
    const xs = projected.map((p) => p[0]);
    const ys = projected.map((p) => p[1]);
    const boxHeight = ys.length ? Math.max(...ys) - Math.min(...ys) : 0;
    return { ...entry, meta, hitShapes, distance, projected, inside, boxHeight };
});

let picked;
if (options.only.length) {
    picked = frames.filter((frame) => options.only.includes(path.basename(frame.name, ".png")));
} else {
    const usable = frames.filter((frame) => frame.distance >= 2.5
        && frame.distance <= options.maxRange && frame.inside && frame.boxHeight >= 45);
    const pool = usable.length ? usable : frames.filter((frame) => frame.inside);
    const ordered = (pool.length ? pool : frames).slice()
        .sort((a, b) => a.distance - b.distance);
    picked = [];
    for (const frame of ordered) {
        if (picked.length >= options.pick) break;
        if (picked.every((other) => Math.abs(Number(other.name.match(/\d+/)[0])
            - Number(frame.name.match(/\d+/)[0])) >= 20)) {
            picked.push(frame);
        }
    }
    picked.sort((a, b) => a.name.localeCompare(b.name));
}

for (const frame of picked) {
    const image = decodePng(frame.file);
    const project = projector(frame.meta);
    for (const shape of frame.hitShapes) drawShape(image, project, shape);
    let left = 0;
    let top = 0;
    let width = Math.min(1280, image.width);
    let height = Math.min(720, image.height);
    const points = frame.hitShapes.map((shape) => project(shape.center)).filter(Boolean);
    if (points.length && image.width > width) {
        const cx = points.reduce((sum, p) => sum + p[0], 0) / points.length;
        const cy = points.reduce((sum, p) => sum + p[1], 0) / points.length;
        left = Math.round(Math.min(Math.max(0, cx - width / 2), image.width - width));
        top = Math.round(Math.min(Math.max(0, cy - height / 2), image.height - height));
    }
    const out = crop(image, left, top, width, height);
    const name = path.basename(frame.name, ".png");
    const suffix = options.static ? "-shapes-before.png" : "-shapes.png";
    writeFileSync(path.join(options.out, name + suffix), encodePng(out));
    console.log(path.join(options.out, name + suffix), "distance",
        frame.distance.toFixed(2), "m");
}
