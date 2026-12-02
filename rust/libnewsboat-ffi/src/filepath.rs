use cxx::{ExternType, type_id};
use libnewsboat::filepath;
#[cfg(unix)]
use std::ffi::OsStr;
#[cfg(unix)]
use std::os::unix::ffi::OsStrExt;

// cxx doesn't allow to share types from other crates, so we have to wrap it
// cf. https://github.com/dtolnay/cxx/issues/496
pub struct PathBuf(pub std::path::PathBuf);

unsafe impl ExternType for PathBuf {
    type Id = type_id!("newsboat::filepath::bridged::PathBuf");
    type Kind = cxx::kind::Opaque;
}

#[cxx::bridge(namespace = "newsboat::filepath::bridged")]
mod bridged {
    extern "Rust" {
        type PathBuf;

        fn create_empty() -> Box<PathBuf>;
        fn create(filepath: Vec<u8>) -> Box<PathBuf>;
        fn create_from_utf8(filepath: &str) -> Box<PathBuf>;
        fn equals(lhs: &PathBuf, rhs: &PathBuf) -> bool;
        fn less_than(lhs: &PathBuf, rhs: &PathBuf) -> bool;
        fn into_bytes(filepath: &PathBuf) -> Vec<u8>;
        fn display(filepath: &PathBuf) -> String;
        fn push(filepath: &mut PathBuf, component: &PathBuf);
        fn clone(filepath: &PathBuf) -> Box<PathBuf>;
        fn is_absolute(filepath: &PathBuf) -> bool;
        fn set_extension(filepath: &mut PathBuf, extension: Vec<u8>) -> bool;
        fn add_extension(filepath: &mut PathBuf, extension: Vec<u8>) -> bool;
        fn starts_with(filepath: &PathBuf, base: &PathBuf) -> bool;
        fn file_name(filepath: &PathBuf, has_result: &mut bool) -> Box<PathBuf>;
    }
}

fn create_empty() -> Box<PathBuf> {
    Box::new(PathBuf(std::path::PathBuf::new()))
}

fn create(filepath: Vec<u8>) -> Box<PathBuf> {
    #[cfg(unix)]
    let filepath = std::path::PathBuf::from(OsStrExt::from_bytes(&filepath));
    #[cfg(windows)]
    let filepath = std::path::PathBuf::from(libnewsboat::utils::locale_to_utf8(&filepath));
    Box::new(PathBuf(filepath))
}

fn create_from_utf8(filepath: &str) -> Box<PathBuf> {
    Box::new(PathBuf(std::path::PathBuf::from(filepath)))
}

fn equals(lhs: &PathBuf, rhs: &PathBuf) -> bool {
    lhs.0 == rhs.0
}

fn less_than(lhs: &PathBuf, rhs: &PathBuf) -> bool {
    lhs.0 < rhs.0
}

fn into_bytes(filepath: &PathBuf) -> Vec<u8> {
    #[cfg(unix)]
    return filepath.0.as_os_str().as_bytes().to_owned();
    #[cfg(windows)]
    libnewsboat::utils::utf8_to_locale(&filepath.0.to_string_lossy())
}

fn display(filepath: &PathBuf) -> String {
    format!("{}", filepath.0.display())
}

fn push(filepath: &mut PathBuf, component: &PathBuf) {
    filepath.0.push(&component.0)
}

fn clone(filepath: &PathBuf) -> Box<PathBuf> {
    Box::new(PathBuf(filepath.0.clone()))
}

fn is_absolute(filepath: &PathBuf) -> bool {
    filepath.0.is_absolute()
}

fn set_extension(filepath: &mut PathBuf, extension: Vec<u8>) -> bool {
    #[cfg(unix)]
    return filepath.0.set_extension(OsStr::from_bytes(&extension));
    #[cfg(windows)]
    filepath
        .0
        .set_extension(libnewsboat::utils::locale_to_utf8(&extension))
}

fn add_extension(filepath: &mut PathBuf, extension: Vec<u8>) -> bool {
    filepath::add_extension(&mut filepath.0, extension)
}

fn starts_with(filepath: &PathBuf, base: &PathBuf) -> bool {
    filepath.0.starts_with(&base.0)
}

fn file_name(filepath: &PathBuf, has_result: &mut bool) -> Box<PathBuf> {
    if let Some(res) = filepath.0.file_name() {
        *has_result = true;
        Box::new(PathBuf(std::path::PathBuf::from(res)))
    } else {
        *has_result = false;
        Box::new(PathBuf(std::path::PathBuf::new()))
    }
}
