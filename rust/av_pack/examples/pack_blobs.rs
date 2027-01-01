// Reads or replaces the data files inside a pack. Meshes and textures stay as they are.
// Usage: cargo run --release --example pack_blobs -- <pack> <folder>            (extract)
//        cargo run --release --example pack_blobs -- <pack> <folder> <new pack>  (write a copy with the folder's files)
use av_pack::pack::{read_pack, write_pack};
use std::{env, error::Error, fs, path::Path};

fn main() -> Result<(), Box<dyn Error>> {
    let args: Vec<String> = env::args().skip(1).collect();
    let [source, folder, target @ ..] = args.as_slice() else {
        return Err("Usage: pack_blobs <pack> <folder> [new pack]".into());
    };
    let mut pack = read_pack(Path::new(source))?;
    fs::create_dir_all(folder)?;
    for blob in &mut pack.blobs {
        let file = Path::new(folder).join(blob.name.rsplit('/').next().unwrap());
        if target.is_empty() {
            fs::write(file, &blob.bytes)?;
        } else if file.exists() {
            blob.bytes = fs::read(file)?;
        }
        println!("{} {}", blob.name, blob.bytes.len());
    }
    if let Some(target) = target.first() {
        write_pack(Path::new(target), &pack)?;
    }
    Ok(())
}
