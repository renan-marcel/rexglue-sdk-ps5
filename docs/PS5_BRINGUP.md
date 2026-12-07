# ReXGlue on Prospero

The port targets PS5 Fat, Slim and Pro from one Prospero build. Fat and Slim share the first validation profile. Pro gets a separate hardware test pass with the same baseline settings. Any Pro-specific improvements will be enabled from capabilities reported by the SDK after the base profile has passed.

| Component | Initial decision |
| --- | --- |
| Recompilation | Use the existing `rexglue codegen` on PC. Build the generated C++ for Prospero in a separate build directory. |
| Runtime | Port guest mappings, TLS, synchronization and module startup before enabling the GPU backend. Keep 512 MiB of guest physical RAM and the existing guest address layout. |
| Graphics | Preserve the Xenos command processor and its resource semantics. The official SDK graphics submission and display backend still needs implementation and validation. The community Vulkan/RADV demo is useful as a display and performance reference. |
| Controls and settings | Adapt DualSense to the existing input driver and keep the existing TOML settings registry. Begin with original internal resolution and expose additional scale choices only after validating resolves, HUD and memory. |
| SDK | Supply the licensed Prospero toolchain and SDK installation on the build machine. Commit only ReXGlue-side code and build instructions. |

## Build the first diagnostic

This small executable uses ReXGlue's platform definitions, recompiled function signature, PPC register storage and endian helpers. It also tests C++ exceptions, thread-local storage across two threads and a 4.5 GiB **virtual address reservation**, enabling access to a single page at the guest physical offset. It reports the host page size to inform the guest mapping design. The diagnostic exercises those building blocks without loading a XEX or initializing graphics.

Initialize the one submodule used by this target:

```sh
git submodule update --init thirdparty/simde
```

In the licensed SDK build environment, set `PROSPERO_TOOLCHAIN_FILE` to the absolute path of the CMake toolchain used by your environment. It must select your Prospero C++ compiler and linker and point them at the installed SDK. Use the generator supported by that environment. The command below uses its configured default.

```sh
cmake -S tools/prospero -B build/prospero-probe \
  -DCMAKE_TOOLCHAIN_FILE="$PROSPERO_TOOLCHAIN_FILE" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build/prospero-probe --config Release
```

The probe requires CMake 3.25+ and C++23. The ReXGlue host tools also have the upstream Clang 20+ requirement. Check the SDK's C++ compatibility using the diagnostic build before changing the port's runtime. Configure and deploy the resulting target through the normal SDK tooling for your development hardware.

To run the comparison on Linux or WSL:

```sh
cmake -S tools/prospero -B build/prospero-host \
  -DREXGLUE_PROSPERO_HOST_TEST=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/prospero-host
ctest --test-dir build/prospero-host --output-on-failure
```

## Hardware validation

| Model | First run | Runtime milestone |
| --- | --- | --- |
| Fat | Record page size and verify all four diagnostic checks pass. | Boot the original test XEX, then render at 1× in SDR. |
| Slim | Record the same checks using the baseline executable. | Repeat the Fat test and compare the frame capture and resource usage. |
| Pro | Run the baseline executable with the same settings. | Reproduce the 1× path before validating higher internal resolution and memory use. |

After the diagnostic, verify shared aliases and the physical offset at 0xE0000000 in the real guest address space. Then wire the title lifecycle and a GPU-null test into the existing runtime, followed by the first Xenos frame, DualSense input and settings persistence. Compare the first frame with the same test on the PC and track GPU submission completion independently from display presentation.
