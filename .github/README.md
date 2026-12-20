# rk3588gpu-mesa

This repository is a fork of [Mesa](https://gitlab.freedesktop.org/mesa/mesa) 26.0.8 with the
changes needed to run the Mesa user-mode drivers on Windows on the Rockchip RK3588 (Mali-G610 MC4):
Vulkan (PanVK), OpenGL (gallium panfrost), Direct3D 10/11/12 front ends, OpenCL (rusticl) and the
Rockchip video decode/encode paths. The kernel-mode driver, the D3D UMD packaging, the Windows
device interfaces and the project documentation live in a separate repository,
[rk3588gpu-win](https://github.com/Meari-Prototype/rk3588gpu-win).

## Where to build

Do not build from this repository directly. Use rk3588gpu-win: it pins a commit of this
repository in `mesa/mesa-source.txt` and `mesa/fetch-mesa.ps1` fetches that commit into
`mesa/src/mesa-26.0.8`. The build entry points are `mesa/build.ps1` (Vulkan, OpenGL, D3D,
video), `mesa/build-opencl.ps1` (OpenCL), `mesa/x4-panfrost.ps1` (panfrost-on-Windows
experiments) and `mesa/package.ps1` (driver packaging); `docs/install/package/build/README.md`
has the prerequisites and the full sequence.

The first commit of the public branch is upstream `mesa-26.0.8`; the project changes are
replayed on top as a small series, one commit per area (build and platform glue, panfrost
common library and WDDM kmod backend, PanVK, the D3D12 front end, gallium panfrost with the
D3D10UMD/D3D9 front ends, rusticl, the Rockchip video code). `git log` shows them in order.

## Where the changes are

| Area | Directory |
|---|---|
| Build glue, subprojects, WDDM platform layer, `src/util` additions | `meson.build`, `subprojects/`, `src/util/`, `src/panfrost/` (top level) |
| panfrost common library, compiler, genxml, WDDM kmod backend | `src/panfrost/lib`, `src/panfrost/compiler`, `src/panfrost/genxml`, `src/panfrost/shared` |
| Vulkan driver for Windows (PanVK) | `src/panfrost/vulkan` |
| Direct3D 12 front end | `src/panfrost/d3d12` |
| gallium (OpenGL) driver and the D3D10UMD/D3D9 front ends | `src/gallium/drivers/panfrost`, `src/gallium/frontends/d3d10umd` |
| OpenCL (rusticl) | `src/gallium/frontends/rusticl` |
| Rockchip video decode/encode helpers and register tables | `src/rockchip` |

## License

The project's own changes are MIT. Files derived from third parties keep their original
license and copyright headers; the SPDX identifier in each file is authoritative. Mesa itself is
mostly MIT, with Khronos headers under Apache-2.0 and a few components under other licenses —
see `licenses/` for the full list. Third-party material added by this fork (test shaders
derived from VK-GL-CTS and Godot, the sampler feedback shaders ported from vkd3d-proton under
LGPL-2.1-or-later, codec tables and test bitstreams) is listed in [THIRD-PARTY.md](THIRD-PARTY.md),
with the license texts in [licenses/](licenses/). `THIRD-PARTY-NOTICES.md` in rk3588gpu-win lists
the third-party components used by the driver package.

## Reporting problems

Please report problems to [rk3588gpu-win](https://github.com/Meari-Prototype/rk3588gpu-win/issues),
not to Mesa, Rockchip or Arm. This fork is maintained independently: it is not affiliated with,
endorsed by, or supported by Mesa, the Khronos Group, Rockchip or Arm, and issues filed upstream
for this code will be closed as out of scope.
