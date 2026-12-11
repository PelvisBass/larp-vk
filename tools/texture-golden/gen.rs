// Golden digests of the fork's GFX10 texture layouts
// (larp crates/larp-formats/src/texture.rs), for libs/texlayout's tests.
// Built by gen.sh next to a copy of texture.rs (`mod texture;`): nothing
// is written into the fork. One line per case: the description, then the
// layout (or the error), every mip's fields, and an FNV-1a hash over
// `offset()` of the sampled elements (all of them for small mips).
// The case list and sampling rule are mirrored in texlayout_test.cpp.
mod texture;
use texture::*;

fn fnv(h: &mut u64, v: u64) {
    for i in 0..8 {
        *h ^= (v >> (8 * i)) & 0xff;
        *h = h.wrapping_mul(0x100000001b3);
    }
}

/// Coordinates sampled along an axis of n elements: all if n <= 48, else 48
/// spread from 0 to n - 1.
fn samples(n: u32) -> Vec<u32> {
    if n <= 48 {
        (0..n).collect()
    } else {
        (0..48u64).map(|i| (i * u64::from(n - 1) / 47) as u32).collect()
    }
}

/// `gen textures`: one line per DXGI format and description, the
/// fork's `Texture::new`: size, alignment, and each plane's offset, stencil
/// flag, size and alignment.
fn textures() {
    let descs: &[(Dimension, u32, u32, u32, u32, u32, u32)] = &[
        (Dimension::Tex2d, 1, 1920, 1080, 1, 1, 1), (Dimension::Tex2d, 1, 333, 97, 3, 0, 1),
        (Dimension::Tex2d, 1, 1, 1, 1, 1, 1), (Dimension::Tex3d, 2, 45, 33, 19, 0, 1),
        (Dimension::Tex1d, 0, 1000, 1, 2, 0, 1), (Dimension::Tex2d, 1, 512, 512, 6, 0, 1),
        (Dimension::Tex2d, 1, 1280, 720, 1, 1, 4),
    ];
    for dxgi in 0..200u32 {
        for &(dim, dim_id, w, h, d, mips, samples) in descs {
            for swizzle in [0u32, 1, 2, 5, 6, 9, 10, 24, 25] {
                let desc = TextureDesc { dimension: dim, width: w, height: h, depth_or_array: d, mips, format: dxgi,
                                         samples, swizzle: Swizzle(swizzle) };
                print!("{dxgi} {dim_id} {w} {h} {d} {mips} {samples} {swizzle}");
                match Texture::new(&desc) {
                    Err(e) => println!(" err {e:?}"),
                    Ok(t) => {
                        print!(" ok {} {}", t.size, t.alignment);
                        for p in &t.planes {
                            print!(" {} {} {} {}", p.offset, p.stencil as u32, p.layout.size, p.layout.alignment);
                        }
                        println!();
                    }
                }
            }
        }
    }
}

fn main() {
    if std::env::args().nth(1).as_deref() == Some("textures") {
        textures();
        return;
    }
    let dims = [(Dimension::Tex1d, 0), (Dimension::Tex2d, 1), (Dimension::Tex3d, 2)];
    let sizes: &[(u32, u32, u32)] = &[
        (1, 1, 1), (7, 5, 3), (64, 64, 1), (100, 37, 6), (257, 129, 9), (1024, 512, 4),
        (13, 4096, 2), (16384, 16384, 1),
    ];
    for &(dim, dim_id) in &dims {
        for swizzle in 0..32u32 {
            for el_log2 in 0..5u32 {
                for &block in &[1u32, 4] {
                    if block == 4 && !(el_log2 == 3 || el_log2 == 4) { continue; }
                    for &(w, h, d) in sizes {
                        let big = w >= 16384;
                        if big && (el_log2 != 4 || dim_id != 1) { continue; }
                        let h = if dim_id == 0 { 1 } else { h };
                        for &full in &[false, true] {
                            for &samples_n in &[1u32, 4] {
                                if samples_n != 1 && (dim_id != 1 || full || swizzle % 3 != 0) { continue; }
                                let longest = w.max(h).max(if dim_id == 2 { d } else { 1 });
                                let mips = if full { 32 - longest.leading_zeros() } else { 1 };
                                let desc = Desc {
                                    dimension: dim, width: w, height: h, depth: d, mips,
                                    element_bytes: 1 << el_log2, block, samples: samples_n,
                                    swizzle: Swizzle(swizzle),
                                };
                                emit(&desc, dim_id);
                            }
                        }
                    }
                }
            }
        }
    }
}

fn emit(d: &Desc, dim_id: u32) {
    print!("{} {} {} {} {} {} {} {} {}", dim_id, d.width, d.height, d.depth, d.mips, d.element_bytes, d.block,
           d.samples, d.swizzle.0);
    let l = match Layout::new(d) {
        Ok(l) => l,
        Err(e) => { println!(" err {:?}", e); return; }
    };
    print!(" ok {} {} {} {} {} {} {} {} {} {} {}", l.block[0], l.block[1], l.block[2], l.thick as u32, l.slices,
           l.slice_size, l.size, l.alignment, l.first_tail_mip, l.addressable() as u32, l.bytes_from(1));
    let mut h: u64 = 0xcbf29ce484222325;
    for (i, m) in l.mips.iter().enumerate() {
        fnv(&mut h, u64::from(m.width)); fnv(&mut h, u64::from(m.height)); fnv(&mut h, u64::from(m.depth));
        fnv(&mut h, u64::from(m.pitch)); fnv(&mut h, u64::from(m.rows)); fnv(&mut h, u64::from(m.depth_pitch));
        fnv(&mut h, m.offset);
        match m.tail {
            Some(t) => { fnv(&mut h, 1); fnv(&mut h, u64::from(t.offset)); fnv(&mut h, u64::from(t.x));
                         fnv(&mut h, u64::from(t.y)); fnv(&mut h, u64::from(t.z)); }
            None => fnv(&mut h, 0),
        }
        let depth = if dim_id == 2 { m.depth } else { l.slices };
        for z in samples(depth) {
            for y in samples(m.height) {
                for x in samples(m.width) {
                    let v = match l.offset(i as u32, x, y, z) {
                        Ok(o) => o,
                        Err(Error::Unsupported) => u64::MAX - 1,
                        Err(_) => u64::MAX,
                    };
                    fnv(&mut h, v);
                }
            }
        }
    }
    println!(" {:016x}", h);
}
