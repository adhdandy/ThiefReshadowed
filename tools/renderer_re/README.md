# Renderer reverse-engineering tools

Used for `docs/RENDERER_MAP.md`. Scratch tools: none of this is built or shipped.

- **`d3d8probe.cpp`: a proxy `d3d8.dll`.** It counts and times every Direct3D 8
  call, records the guest call site of each one, and logs one whole frame
  (frame 1500) with guest call chains for draws.
  - Build (32-bit MSVC prompt):
    `cl /O2 /EHsc /MT /LD d3d8probe.cpp /Fe:d3d8.dll /link /EXPORT:Direct3DCreate8=_Direct3DCreate8@4`.
  - Install it in a **scratch copy** of `dist`: rename `vulkan\d3d8.dll` to
    `vulkan\d3d8_dxvk.dll` and put the probe in its place.
  - It writes `d3d8probe.log`, `d3d8probe_sites.txt`, `d3d8probe_frame.txt`
    and `d3d8probe_shaders.txt` next to itself.
- **Analysis scripts.**
  - `index.py` indexes every guest function into `index.pkl`, using
    `tools/recomp`.
  - `fn.py` finds the function that contains an address.
  - `summ.py` summarises a function's Direct3D calls.
  - `fdis.py` disassembles a function.
  - `table.py` builds the call-site table from a frame log.

  Paths to `T3Main.exe` and the repo are hard-coded at the top of each
  script.
