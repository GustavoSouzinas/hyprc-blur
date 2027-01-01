# Build validation

The standalone test suite runs in GitHub Actions on pull requests and pushes
to `main`. It covers the motion history and CPU rasterizer with regular
compiler flags and with AddressSanitizer and UndefinedBehaviorSanitizer.

To run the same tests locally:

```bash
make test
make clean
make test TEST_CXXFLAGS="-std=c++20 -O1 -g -Wall -Wextra -Wpedantic -fsanitize=address,undefined -fno-omit-frame-pointer"
```

The plugin build requires Hyprland development headers matching the running
compositor, `pkg-config`, and a C++23 compiler. Check the installed version
with `pkg-config --modversion hyprland`, then run `make plugin`.
`scripts/validate-local.sh` also checks the local Hyprland environment and
runs the tests. Neither command loads the plugin.

A successful build does not verify cursor rendering. Test loading and
unloading in a disposable Hyprland session before using the plugin in a
primary session.
