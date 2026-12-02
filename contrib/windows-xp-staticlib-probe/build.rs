fn main() {
    // Configure the Rust static library's Windows runtime/link dependencies.
    // The final C++ link is performed by the CI workflow, as it will be for
    // Newsboat itself.
    thunk::thunk();
}
