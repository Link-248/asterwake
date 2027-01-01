// Compiled inside the pinned NUP importer. Keep just the original index and
// package metadata alongside NX. Rebuild extents by digest, including files
// shadowed by updates. Never extract paths supplied by the game.
use super::*;

pub(crate) fn convert(
    nup: &Path, nx: &Path, index: &Path, restore: bool, limits: &ImportLimits, options: &WriterOptions,
) -> Result<(), WriterError> {
    if restore {
        rebuild(index, nx, nup, limits, options)?;
    }
    // Verify both actual payloads (not just the two manifests) before the
    // caller can commit either direction. Never allow skipped add-ons here.
    check_nup(nup, nx, false, limits, options)?;
    if !restore {
        let mut input = File::open(nup)?;
        let (toc, _) = read_toc(&mut input, limits)?;
        let available = crate::recipe::archive_digests(nx, options)?;
        if toc.files.iter().any(|f| !available.contains(&(f.size, f.sha256))) {
            return Err(bad("NX cannot restore every NUP file"));
        }
        let mut out = File::create_new(index)?;
        let mut header = [0u8; SUPERBLOCK];
        input.rewind()?;
        input.read_exact(&mut header)?;
        // The table may stand anywhere in the NUP. In the index, and so in a rebuilt NUP, it follows the header.
        input.seek(SeekFrom::Start(u64_at(&header, 8)))?;
        header[4..6].copy_from_slice(&(SUPERBLOCK as u16).to_le_bytes());
        header[8..16].copy_from_slice(&(SUPERBLOCK as u64).to_le_bytes());
        out.write_all(&header)?;
        copy_exact(&mut input, &mut out, u64_at(&header, 16))?;
        for p in &toc.packages {
            input.seek(SeekFrom::Start(p.meta_offset))?;
            copy_exact(&mut input, &mut out, p.meta_size as u64)?;
        }
        out.sync_all()?;
    }
    cancelled(&options.cancellation)
}

fn copy_exact(input: &mut File, output: &mut File, size: u64) -> Result<(), WriterError> {
    if io::copy(&mut input.take(size), output)? != size {
        return Err(bad("Incomplete NUP metadata"));
    }
    Ok(())
}

fn rebuild(
    index: &Path, nx: &Path, output: &Path, limits: &ImportLimits, options: &WriterOptions,
) -> Result<(), WriterError> {
    let mut input = File::open(index)?;
    let mut header = [0u8; SUPERBLOCK];
    input.read_exact(&mut header)?;
    // Validate against the recorded original length, without a sparse file.
    let (toc, _) = read_toc_with_length(&mut input, limits, u64_at(&header, 64))?;
    input.rewind()?;
    let mut prefix = vec![0; u64_at(&header, 8) as usize + u64_at(&header, 16) as usize];
    input.read_exact(&mut prefix)?;
    let table = &mut prefix[u64_at(&header, 8) as usize..];
    let mut out = File::create_new(output)?;
    let blob = (u64_at(&header, 8) + table.len() as u64 + 15) & !15;
    out.seek(SeekFrom::Start(blob))?;
    for (i, p) in toc.packages.iter().enumerate() {
        // Even a zero-length metadata range must point inside the rebuilt file.
        let at = 0x30 + i * PACKAGE + 32;
        table[at..at + 8].copy_from_slice(&out.stream_position()?.to_le_bytes());
        copy_exact(&mut input, &mut out, p.meta_size as u64)?;
    }
    if input.stream_position()? != input.metadata()?.len() {
        return Err(bad("Unexpected NUP index data"));
    }

    let known = crate::recipe::archive_files(nx, options)?;
    let mut archive = File::open(nx)?;
    let mut decoder = zstd::bulk::Decompressor::new()?;
    decoder.set_parameter(zstd::zstd_safe::DParameter::WindowLogMax(20))?;
    let mut stored = Vec::new();
    let mut logical = Vec::new();
    let mut seen = BTreeMap::new();
    let start = 0x30 + toc.packages.len() * PACKAGE + toc.dirs.len() * DIRECTORY;
    options.progress.add_total(toc.files.iter().map(|f| f.size).sum());
    for (i, f) in toc.files.iter().enumerate() {
        cancelled(&options.cancellation)?;
        if f.size == 0 { continue; }
        let key = (f.size, f.sha256);
        let (offset, size, codec) = if let Some(extent) = seen.get(&key) {
            *extent
        } else {
            let file = known.get(&key).ok_or_else(|| bad("Missing NUP file in NX"))?;
            let offset = (out.stream_position()? + 15) & !15;
            out.seek(SeekFrom::Start(offset))?;
            let mut stream = |dest: &mut dyn Write| -> Result<(), WriterError> {
                for b in &file.blocks {
                    cancelled(&options.cancellation)?;
                    archive.seek(SeekFrom::Start(b.offset))?;
                    stored.resize(b.stored_size as usize, 0);
                    archive.read_exact(&mut stored)?;
                    match b.codec {
                        0 if b.stored_size == b.logical_size => dest.write_all(&stored)?,
                        1 => {
                            logical.resize(b.logical_size as usize, 0);
                            if decoder.decompress_to_buffer(&stored, &mut logical[..])? != logical.len() {
                                return Err(bad("NX block size mismatch"));
                            }
                            dest.write_all(&logical)?;
                        }
                        _ => return Err(bad("Invalid NX block")),
                    }
                }
                Ok(())
            };
            if f.codec == 1 {
                let mut encoder = zstd::stream::write::Encoder::new(&mut out, 3)?;
                encoder.set_pledged_src_size(Some(f.size))?;
                stream(&mut encoder)?;
                encoder.finish()?;
            } else {
                stream(&mut out)?;
            }
            let extent = (offset, out.stream_position()? - offset, f.codec);
            seen.insert(key, extent);
            extent
        };
        let at = start + i * FILE;
        table[at+16..at+24].copy_from_slice(&offset.to_le_bytes());
        table[at+24..at+32].copy_from_slice(&size.to_le_bytes());
        table[at+64] = codec;
        options.progress.add_done(f.size);
    }
    let digest = crate::hash::sha256(table);
    prefix[24..56].copy_from_slice(&digest);
    prefix[56..64].copy_from_slice(&blob.to_le_bytes());
    prefix[64..72].copy_from_slice(&out.stream_position()?.to_le_bytes());
    out.rewind()?;
    out.write_all(&prefix)?;
    out.sync_all()?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::import::synthetic_nup::{addon, base, build, update, Node};

    const APP: u64 = 0x0400_0000_0000_1000;
    const HIDDEN: &str = "aw-emulated";

    // Android's shared storage lets an app pass through /storage/emulated but answers ENOENT to a
    // stat of that folder itself. Do the same for one ancestor of every folder used below.
    #[no_mangle]
    unsafe extern "C" fn fstatat(
        dir: libc::c_int, name: *const libc::c_char, out: *mut libc::stat, flags: libc::c_int,
    ) -> libc::c_int {
        type Real = unsafe extern "C" fn(libc::c_int, *const libc::c_char, *mut libc::stat, libc::c_int) -> libc::c_int;
        if std::ffi::CStr::from_ptr(name).to_bytes() == HIDDEN.as_bytes() {
            #[cfg(target_os = "macos")]
            { *libc::__error() = libc::ENOENT; }
            #[cfg(target_os = "linux")]
            { *libc::__errno_location() = libc::ENOENT; }
            return -1;
        }
        let real = libc::dlsym(libc::RTLD_NEXT, c"fstatat".as_ptr());
        assert!(!real.is_null());
        std::mem::transmute::<*mut libc::c_void, Real>(real)(dir, name, out, flags)
    }

    #[test]
    fn missing_folder_is_named() {
        let missing = std::env::temp_dir().join("aw-no-such-stage");
        let error = crate::import::SourceRoot::open(&missing).unwrap_err().to_string();
        assert!(error.contains("aw-no-such-stage"), "{error}");
        let dir = std::env::temp_dir().join(format!("aw-named-{}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        let error = crate::import::SourceRoot::open(&dir).unwrap().list("romfs/gone", 8).unwrap_err().to_string();
        assert!(error.contains("romfs"), "{error}");
        fs::remove_dir(&dir).unwrap();
    }

    /// The same NUP with its table `gap` bytes after the header, or last in the file
    fn moved(nup: &[u8], gap: Option<usize>) -> Vec<u8> {
        let size = u64_at(nup, 16) as usize;
        let mut table = nup[SUPERBLOCK..SUPERBLOCK + size].to_vec();
        let mut out = nup.to_vec();
        let at = if let Some(gap) = gap {
            out.splice(SUPERBLOCK..SUPERBLOCK, vec![0; gap]);
            let files = 0x30 + u32_at(&table, 4) as usize * PACKAGE + u64_at(&table, 8) as usize * DIRECTORY;
            let packages = (0..u32_at(&table, 4) as usize).map(|i| 0x30 + i * PACKAGE + 32);
            for field in packages.chain((0..u64_at(&table, 16) as usize).map(|i| files + i * FILE + 16)) {
                let old = u64_at(&table, field);
                if old != 0 { table[field..field + 8].copy_from_slice(&(old + gap as u64).to_le_bytes()); }
            }
            let blob = u64_at(nup, 56) + gap as u64;
            out[56..64].copy_from_slice(&blob.to_le_bytes());
            SUPERBLOCK + gap
        } else {
            out[SUPERBLOCK..SUPERBLOCK + size].fill(0);
            out.resize((out.len() + 15) & !15, 0);
            out.len()
        };
        out.resize(out.len().max(at + size), 0);
        out[at..at + size].copy_from_slice(&table);
        out[8..16].copy_from_slice(&(at as u64).to_le_bytes());
        out[24..56].copy_from_slice(&crate::hash::sha256(&table));
        let end = out.len() as u64;
        out[64..72].copy_from_slice(&end.to_le_bytes());
        out
    }

    #[test]
    fn round_trip() {
        for (compressed, place) in [(false, "first"), (true, "first"), (true, "gap"), (false, "last")] {
            let top = std::env::temp_dir().join(format!("aw-restore-{}-{compressed}-{place}", std::process::id()));
            let dir = top.join(HIDDEN).join("0");
            fs::create_dir_all(&dir).unwrap();
            let nup = dir.join("game.nup");
            let nx = dir.join("game.nx");
            let index = dir.join("game.nx.index");
            let mut game = base(APP);
            let files = game.romfs.as_mut().unwrap();
            files.push(Node::File("empty", vec![]));
            files.push(Node::File("repeat", vec![7; 5000]));
            files.push(Node::File("big", vec![8; 3 << 20]));
            let mut patch = update(APP, 65536, 0);
            patch.meta.clear();
            let mut original = build(&[game, patch], compressed);
            // Valid empty metadata at EOF. Repacking shortens this container.
            original.extend_from_slice(&[0; 65536]);
            let end = (original.len() as u64).to_le_bytes();
            original[64..72].copy_from_slice(&end);
            let offset = SUPERBLOCK + 0x30 + PACKAGE + 32;
            original[offset..offset + 8].copy_from_slice(&end);
            let toc_end = SUPERBLOCK + u64_at(&original, 16) as usize;
            let digest = crate::hash::sha256(&original[SUPERBLOCK..toc_end]);
            original[24..56].copy_from_slice(&digest);
            if place != "first" { original = moved(&original, (place == "gap").then_some(0x100)); }
            fs::write(&nup, &original).unwrap();
            let run = |cmd: &str, extra: &[&str]| {
                let mut args = vec![cmd.into(), nup.display().to_string(), nx.display().to_string()];
                if matches!(cmd, "restore-nup" | "index-nup") { args.push(index.display().to_string()); }
                args.extend(extra.iter().map(|s| s.to_string()));
                args.push("--frontend".into());
                crate::cli::run(args, None, Some(Default::default()))
            };
            run("pack-nup", &["--platform", "switch2", "--no-trail", "--skip-dlc"]).unwrap();
            run("index-nup", &[]).unwrap();
            assert!(index.metadata().unwrap().len() < 64 * 1024);
            assert!(run("restore-nup", &[]).is_err()); // never overwrite
            assert_eq!(fs::read(&nup).unwrap(), original);
            fs::remove_file(&nup).unwrap();
            run("restore-nup", &[]).unwrap();
            run("check-nup", &[]).unwrap();
            assert!(nup.metadata().unwrap().len() < original.len() as u64);

            // A disk that fills up at any point and a damaged archive all end in an error, and leave the
            // archive and its index as they were: they can be the player's only copy.
            let (whole, kept, listed) = (nup.metadata().unwrap().len(), fs::read(&nx).unwrap(), fs::read(&index).unwrap());
            let rebuilt = fs::read(&nup).unwrap();
            unsafe {
                libc::signal(libc::SIGXFSZ, libc::SIG_IGN);
                let mut old: libc::rlimit = std::mem::zeroed();
                assert_eq!(libc::getrlimit(libc::RLIMIT_FSIZE, &mut old), 0);
                for part in 0..16 {
                    fs::remove_file(&nup).unwrap();
                    let full = libc::rlimit { rlim_cur: (whole * part / 16) as _, rlim_max: old.rlim_max };
                    assert_eq!(libc::setrlimit(libc::RLIMIT_FSIZE, &full), 0);
                    let ended = run("restore-nup", &[]);
                    assert_eq!(libc::setrlimit(libc::RLIMIT_FSIZE, &old), 0);
                    assert!(ended.is_err(), "restored on a full disk ({part}/16)");
                    assert!(fs::read(&nx).unwrap() == kept && fs::read(&index).unwrap() == listed);
                    if !nup.exists() { fs::write(&nup, []).unwrap(); }
                }
            }
            for at in (0..kept.len()).step_by(kept.len() / 40 + 1) {
                let mut damaged = kept.clone();
                damaged[at] ^= 1;
                fs::write(&nx, &damaged).unwrap();
                fs::remove_file(&nup).unwrap();
                if run("restore-nup", &[]).is_ok() { assert!(fs::read(&nup).unwrap() == rebuilt, "damage at {at} came through"); }
                if !nup.exists() { fs::write(&nup, []).unwrap(); }
            }
            fs::write(&nx, &kept).unwrap();

            let mut bad_index = fs::read(&index).unwrap();
            bad_index[SUPERBLOCK + 5] ^= 1;
            fs::write(&index, bad_index).unwrap();
            fs::remove_file(&nup).unwrap();
            assert!(run("restore-nup", &[]).is_err());
            assert!(nx.is_file());
            fs::remove_file(&index).unwrap();
            fs::write(&nup, build(&[base(APP), update(APP, 65536, 0), addon(APP)], compressed)).unwrap();
            assert!(run("index-nup", &[]).is_err());
            assert!(!index.exists());
            fs::remove_dir_all(&top).unwrap();
        }
    }
}
