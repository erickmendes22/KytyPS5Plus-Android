#!/usr/bin/env bash
set -euo pipefail
repo_root=$(pwd)
temp_dir=$(mktemp -d)
trap 'rm -rf "$temp_dir"' EXIT
cd "$temp_dir"
checkout() {
    git init -q "$3"
    git -C "$3" fetch -q --depth 1 "$1" "$2"
    git -C "$3" checkout -q --detach FETCH_HEAD
}
git init -q integration
git -C integration fetch --depth 1 https://github.com/erickmendes22/KytyPS5Plus-Android.git 7c41be3d4783d3b8540f21e39a8e4df0173fe21f
git -C integration checkout -q FETCH_HEAD -- scripts/pkg-extractor-ps5
checkout https://github.com/not-so-vishal/pkg-extractor-android.git e7ca4f3d8b54d4f08eec8e9ebf5124570d19b2c9 app
checkout https://github.com/awake-devel/pkg-to-anyps5.git 2e9b12267840f9777f8d825335c4b4938160d9c4 rust
python3 integration/scripts/pkg-extractor-ps5/patch_sources.py app rust
python3 integration/scripts/pkg-extractor-ps5/patch_large_fpkg.py rust
cd rust
rustup target add aarch64-linux-android
cargo test --lib metadata_scan_handles_a_last_file_larger_than_one_gib
export CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER="$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android28-clang"
cargo build --release --lib --target aarch64-linux-android
install -Dm644 target/aarch64-linux-android/release/libpkg_to_anyps5.so "$repo_root/android/app/src/main/jniLibs/arm64-v8a/libps5extract.so"
