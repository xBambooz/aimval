use std::io::{self, Read, Write};
use std::sync::mpsc::{sync_channel, Receiver, SyncSender};
use std::thread;
use xxhash_rust::xxh3::Xxh3;

const BLOCK_SIZE: usize = 4 * 1024 * 1024;
const COMPRESSION_LEVEL: i32 = 6;
const MAX_WORKERS: usize = 8;
const BLOCK_HEADER_SIZE: u64 = 4;

#[cfg(any(not(windows), test))]
use zstd_sys::{ZSTD_compress, ZSTD_compressBound, ZSTD_decompress, ZSTD_isError};

// Use the vcpkg DLL already staged by the Windows native build.
#[cfg(all(windows, not(test)))]
#[link(name = "zstd", kind = "raw-dylib")]
extern "C" {
    fn ZSTD_compressBound(size: usize) -> usize;
    fn ZSTD_compress(
        output: *mut std::ffi::c_void,
        capacity: usize,
        input: *const std::ffi::c_void,
        len: usize,
        level: i32,
    ) -> usize;
    fn ZSTD_decompress(
        output: *mut std::ffi::c_void,
        capacity: usize,
        input: *const std::ffi::c_void,
        len: usize,
    ) -> usize;
    fn ZSTD_isError(code: usize) -> u32;
}

fn invalid_block() -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, "invalid pack compression block")
}

pub(crate) fn valid_lengths(decoded_size: u64, stored_size: u64) -> bool {
    let blocks = decoded_size.div_ceil(BLOCK_SIZE as u64);
    blocks > 0 && blocks <= stored_size / (BLOCK_HEADER_SIZE + 1)
}

// Runs one step on its own thread, one item at a time and in order.
struct Worker<T, U> {
    input: SyncSender<T>,
    output: Receiver<io::Result<U>>,
}

impl<T: Send, U: Send> Worker<T, U> {
    fn new<'scope>(scope: &'scope thread::Scope<'scope, '_>, step: fn(T) -> io::Result<U>) -> Self
    where
        T: 'scope,
        U: 'scope,
    {
        let (input, pending) = sync_channel::<T>(1);
        let (done, output) = sync_channel(1);
        scope.spawn(move || {
            for item in pending {
                if done.send(step(item)).is_err() {
                    break;
                }
            }
        });
        Self { input, output }
    }

    fn send(&self, item: T) -> io::Result<()> {
        self.input.send(item).map_err(|_| invalid_block())
    }

    fn receive(&self) -> io::Result<U> {
        self.output.recv().map_err(|_| invalid_block())?
    }
}

struct Encoded {
    stored: Vec<u8>,
    decoded_size: usize,
}

fn encode(bytes: Vec<u8>) -> io::Result<Encoded> {
    let mut encoded = Vec::<u8>::with_capacity(unsafe { ZSTD_compressBound(bytes.len()) });
    let size = unsafe {
        ZSTD_compress(
            encoded.as_mut_ptr().cast(),
            encoded.capacity(),
            bytes.as_ptr().cast(),
            bytes.len(),
            COMPRESSION_LEVEL,
        )
    };
    if unsafe { ZSTD_isError(size) } != 0 {
        return Err(io::Error::other("Zstandard pack compression failed"));
    }
    // Zstandard initialized this many bytes.
    unsafe { encoded.set_len(size) };
    let decoded_size = bytes.len();
    let stored = if size < decoded_size { encoded } else { bytes };
    Ok(Encoded {
        stored,
        decoded_size,
    })
}

// Compresses blocks on several threads and stores them in order, so the thread count never
// changes the file.
pub(crate) struct BlockWriter<'scope, 'env, W> {
    output: W,
    block: Vec<u8>,
    hasher: Xxh3,
    decoded_size: u64,
    scope: &'scope thread::Scope<'scope, 'env>,
    workers: Vec<Worker<Vec<u8>, Encoded>>,
    max_workers: usize,
    sent: usize,
}

impl<'scope, 'env, W: Write> BlockWriter<'scope, 'env, W> {
    pub(crate) fn new(output: W, hasher: Xxh3, scope: &'scope thread::Scope<'scope, 'env>) -> Self {
        // Players import packs in the background, so leave half of the CPU alone.
        let cores = thread::available_parallelism().map_or(1, usize::from);
        Self {
            output,
            block: Vec::new(),
            hasher,
            decoded_size: 0,
            scope,
            workers: Vec::new(),
            max_workers: (cores / 2).clamp(1, MAX_WORKERS),
            sent: 0,
        }
    }

    fn store(&mut self, encoded: Encoded) -> io::Result<()> {
        let header = (encoded.stored.len() as u32).to_le_bytes();
        self.output.write_all(&header)?;
        self.output.write_all(&encoded.stored)?;
        self.hasher.update(&header);
        self.hasher.update(&encoded.stored);
        self.decoded_size += encoded.decoded_size as u64;
        Ok(())
    }

    fn send_block(&mut self) -> io::Result<()> {
        let index = self.sent % self.max_workers;
        if index == self.workers.len() {
            self.workers.push(Worker::new(self.scope, encode));
        } else {
            // This worker holds the oldest block.
            let encoded = self.workers[index].receive()?;
            self.store(encoded)?;
        }
        self.workers[index].send(std::mem::take(&mut self.block))?;
        self.sent += 1;
        Ok(())
    }

    pub(crate) fn finish(mut self) -> io::Result<(u64, u64)> {
        if !self.block.is_empty() {
            if self.sent == 0 {
                let encoded = encode(std::mem::take(&mut self.block))?;
                self.store(encoded)?;
            } else {
                self.send_block()?;
            }
        }
        for block in self.sent - self.workers.len()..self.sent {
            let encoded = self.workers[block % self.max_workers].receive()?;
            self.store(encoded)?;
        }
        self.hasher.update(&self.decoded_size.to_le_bytes());
        Ok((self.decoded_size, self.hasher.digest()))
    }
}

impl<W: Write> Write for BlockWriter<'_, '_, W> {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        if self.block.capacity() == 0 && self.sent != 0 {
            self.block.reserve_exact(BLOCK_SIZE);
        }
        let count = bytes.len().min(BLOCK_SIZE - self.block.len());
        self.block.extend_from_slice(&bytes[..count]);
        if self.block.len() == BLOCK_SIZE {
            self.send_block()?;
        }
        Ok(count)
    }

    fn flush(&mut self) -> io::Result<()> {
        self.output.flush()
    }
}

#[derive(Default)]
struct Block {
    encoded: Vec<u8>,
    decoded: Vec<u8>,
    stored: usize,
    size: usize,
}

impl Block {
    fn bytes(&self) -> &[u8] {
        if self.stored == self.size {
            &self.encoded[..self.stored]
        } else {
            &self.decoded
        }
    }

    fn decode(mut self) -> io::Result<Self> {
        if self.stored == self.size {
            return Ok(self);
        }
        self.decoded.clear();
        self.decoded.reserve(self.size);
        let written = unsafe {
            ZSTD_decompress(
                self.decoded.as_mut_ptr().cast(),
                self.size,
                self.encoded.as_ptr().cast(),
                self.stored,
            )
        };
        if written != self.size {
            return Err(invalid_block());
        }
        // Zstandard initialized the entire allocation when it returned the exact length.
        unsafe { self.decoded.set_len(written) };
        Ok(self)
    }
}

pub(crate) struct BlockReader<R> {
    input: R,
    decoded_size: u64,
    remaining: u64,
    stored_remaining: u64,
    hasher: Xxh3,
    workers: Vec<Worker<Block, Block>>,
    next_worker: usize,
    output: Block,
    position: usize,
}

impl<R: Read> BlockReader<R> {
    pub(crate) fn new<'scope>(
        input: R,
        decoded_size: u64,
        stored_size: u64,
        hasher: Xxh3,
        scope: &'scope thread::Scope<'scope, '_>,
    ) -> io::Result<Self> {
        let mut reader = Self {
            input,
            decoded_size,
            remaining: decoded_size,
            stored_remaining: stored_size,
            hasher,
            workers: Vec::new(),
            next_worker: 0,
            output: Block::default(),
            position: 0,
        };
        let cores = thread::available_parallelism().map_or(1, usize::from);
        let workers = (decoded_size / BLOCK_SIZE as u64).min(cores.min(MAX_WORKERS) as u64);
        if workers >= 2 {
            for _ in 0..workers {
                let worker = Worker::new(scope, Block::decode);
                worker.send(reader.read_block(Block::default())?)?;
                reader.workers.push(worker);
            }
        }
        Ok(reader)
    }

    fn read_block(&mut self, mut block: Block) -> io::Result<Block> {
        let size = self.remaining.min(BLOCK_SIZE as u64) as usize;
        let mut header = [0; BLOCK_HEADER_SIZE as usize];
        self.input.read_exact(&mut header)?;
        let stored = u32::from_le_bytes(header) as usize;
        let total = stored as u64 + BLOCK_HEADER_SIZE;
        if stored == 0 || stored > size || total > self.stored_remaining {
            return Err(invalid_block());
        }
        if block.encoded.len() < stored {
            block.encoded.resize(stored, 0);
        }
        let encoded = &mut block.encoded[..stored];
        self.input.read_exact(encoded)?;
        self.hasher.update(&header);
        self.hasher.update(encoded);
        self.remaining -= size as u64;
        self.stored_remaining -= total;
        block.stored = stored;
        block.size = size;
        Ok(block)
    }

    pub(crate) fn finish(mut self) -> io::Result<u64> {
        if self.remaining != 0
            || self.stored_remaining != 0
            || self.position != self.output.bytes().len()
        {
            return Err(invalid_block());
        }
        self.hasher.update(&self.decoded_size.to_le_bytes());
        Ok(self.hasher.digest())
    }
}

impl<R: Read> Read for BlockReader<R> {
    fn read(&mut self, bytes: &mut [u8]) -> io::Result<usize> {
        if bytes.is_empty() {
            return Ok(0);
        }
        if self.position == self.output.bytes().len() {
            self.output = if self.workers.is_empty() {
                if self.remaining == 0 {
                    return Ok(0);
                }
                let recycled = std::mem::take(&mut self.output);
                self.read_block(recycled)?.decode()?
            } else {
                let index = self.next_worker % self.workers.len();
                if self.next_worker as u64 >= self.decoded_size.div_ceil(BLOCK_SIZE as u64) {
                    return Ok(0);
                }
                let decoded = self.workers[index].receive()?;
                if self.remaining != 0 {
                    let recycled = std::mem::take(&mut self.output);
                    let block = self.read_block(recycled)?;
                    self.workers[index].send(block)?;
                }
                self.next_worker += 1;
                decoded
            };
            self.position = 0;
        }
        let read = (&self.output.bytes()[self.position..]).read(bytes)?;
        self.position += read;
        Ok(read)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn write(bytes: &[u8], max_workers: usize) -> (Vec<u8>, (u64, u64)) {
        let mut output = Vec::new();
        let sums = thread::scope(|scope| {
            let mut writer = BlockWriter::new(&mut output, Xxh3::new(), scope);
            writer.max_workers = max_workers;
            writer.write_all(bytes).unwrap();
            writer.finish().unwrap()
        });
        (output, sums)
    }

    #[test]
    fn thread_count_never_changes_the_stored_blocks() {
        let mut state = 191_u32;
        let bytes: Vec<u8> = (0..BLOCK_SIZE * 7 + 9)
            .map(|index| {
                state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                // Mixes blocks that compress with blocks that are stored as they are.
                let shift = if index / BLOCK_SIZE % 2 == 0 { 24 } else { 30 };
                (state >> shift) as u8
            })
            .collect();
        for size in [
            0,
            9,
            BLOCK_SIZE,
            BLOCK_SIZE + 1,
            BLOCK_SIZE * 2,
            bytes.len(),
        ] {
            let (stored, sums) = write(&bytes[..size], 1);
            assert_eq!(sums.0, size as u64);
            for workers in [2, 3, 8] {
                assert!(write(&bytes[..size], workers) == (stored.clone(), sums));
            }
            let decoded = thread::scope(|scope| {
                let total = stored.len() as u64;
                let mut reader =
                    BlockReader::new(&stored[..], sums.0, total, Xxh3::new(), scope).unwrap();
                let mut decoded = Vec::new();
                reader.read_to_end(&mut decoded).unwrap();
                assert_eq!(reader.finish().unwrap(), sums.1);
                decoded
            });
            assert!(decoded == bytes[..size]);
        }
    }

    #[test]
    fn a_failed_write_stops_the_workers() {
        struct Full;
        impl Write for Full {
            fn write(&mut self, _: &[u8]) -> io::Result<usize> {
                Err(io::Error::other("disk full"))
            }
            fn flush(&mut self) -> io::Result<()> {
                Ok(())
            }
        }
        let error = thread::scope(|scope| {
            let mut writer = BlockWriter::new(Full, Xxh3::new(), scope);
            writer.max_workers = 2;
            writer.write_all(&vec![0; BLOCK_SIZE * 5]).unwrap_err()
        });
        assert_eq!(error.to_string(), "disk full");
    }
}
