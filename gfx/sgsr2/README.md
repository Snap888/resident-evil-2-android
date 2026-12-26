# Qualcomm SGSR 2 integration (Adreno 740)

Upstream: https://github.com/SnapdragonGameStudios/snapdragon-gsr/tree/main/sgsr/v2  
License: BSD-3-Clause; see [LICENSE](LICENSE).

## Included shader variants

- `shaders/2pass_fs`: mobile-oriented 2-pass fragment path (vertex + Convert + Upscale).
- `shaders/2pass_cs`: 2-pass compute path (Convert + Upscale).

`gfx/dxvk/prepare_269.py` compiles these sources with glslangValidator into Vulkan SPIR-V and generated C headers under the prepared DXVK build tree. `gfx/dxvk/CMakeLists_269.txt` validates their presence and exposes the generated include directory.

## Runtime status

The launcher can persist and pass mode (Off / FS / CS), render-scale and quality selections to the native runtime. The runtime intentionally does not dispatch the shaders yet. A correct temporal upscaler needs the game actual scene-color, depth and motion-vector resources, plus camera reprojection/jitter/exposure history. The current D3D11-to-DXVK bridge does not yet export that resource set to a post-processing stage.

The final swapchain image is **not** a valid substitute for those inputs: using it would cause HUD/text to be resampled and would produce invalid temporal history. Until resource discovery and binding are implemented, the selected mode is logged as `blocked_missing_game_inputs` and the original DXVK path is unchanged.

## Native-resolution UI requirement

The intended insertion point is between the game 3D scene resolve and UI composition. SGSR 2 must output to the native display extent; UI is then drawn at native resolution. Do not upscale after the UI has been composited.

## GPU timing

DXVK 2.6.9 optional `HP_GPU_TIMESTAMPS` query ring reports completed GPU command-list execution time asynchronously. Enable **GPU timestamps** in the launcher. It is independent of CPU-side Present/WSI timings. Unsupported timestamp queues are reported by the backend and do not stall the render thread.
