# Embedded Vein server core

This Blood library takes HEVC access units, stereo samples, input and acknowledgements. Its first host is [NanoKVM](../../servers/nanokvm). The host supplies the encoder, session, packet history, clock and USB devices. The library opens no sockets and starts no threads.

`package.blood` exports the `nv_*` C ABI. `bridge.h` and `native.c` wrap it with per-session buffers. Keep one `nv_core` per session, serialise calls and release it with `nv_free`. `nv_video_output` survives audio and input calls until the next picture. Copy other output before the next call. This lets the host send audio between fragments of a large keyframe.

Run `blood test` here with Blood 0.0.24 for the framing tests. `./build.sh nanokvm` at the repository root also builds the RV64GC LP64D library and checks it against the host and the iPhone receiver. The patched compiler supports scalar, pointer and slice C calls on this target. The SDK gets a separate archive without `.riscv.attributes` after the build verifies every object's ISA and ABI.
