use std::{env, fs, path::PathBuf};

fn main() {
    let root = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap()).join("../../..");
    let (src, hlua) = (root.join("src"), root.join("hlua"));
    let mut b = cc::Build::new();
    for dir in [&src, &hlua] {
        println!("cargo:rerun-if-changed={}", dir.display());
        for e in fs::read_dir(dir).unwrap() {
            let p = e.unwrap().path();
            let n = p.file_name().unwrap().to_str().unwrap();
            if n.ends_with(".c") && n != "lua.c" && n != "luac.c" {
                b.file(&p);
            }
        }
    }
    b.include(&src).include(&hlua).warnings(false);
    match env::var("CARGO_CFG_TARGET_OS").unwrap().as_str() {
        "linux" => {
            b.define("LUA_USE_LINUX", None);
            println!("cargo:rustc-link-lib=dl");
            println!("cargo:rustc-link-lib=m");
        }
        "macos" => {
            b.define("LUA_USE_MACOSX", None);
        }
        _ => {}
    }
    b.compile("hlua");
}
