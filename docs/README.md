# Documentation

| Document | What it is |
|---|---|
| [`status.md`](status.md) | Where things stand, and what is next. Start here |
| [`plan.md`](plan.md) | The plan: the portability rule, workstreams W1–W5, milestones, decisions (§10) |
| [`../specs/`](../specs/README.md) | How console behaviour maps onto Vulkan (S0–S8) |

## Reports

| Document | What it is |
|---|---|
| [`reports/pre-lockdown-report.md`](reports/pre-lockdown-report.md) | Milestone M6: pass rates, replay scoreboard, lock-down checklist |
| [`reports/m1-emitter-worklist.md`](reports/m1-emitter-worklist.md) | Every DXIL operation the game uses and its SPIR-V form; the shader census |
| [`reports/structurizer-eval.md`](reports/structurizer-eval.md) | Evaluation of dxil-spirv's control-flow structurizer |
| [`reports/replacement-shaders.md`](reports/replacement-shaders.md) | The fork's hand-written replacement shaders under Vulkan |

## Guides

| Document | What it is |
|---|---|
| [`guides/running-the-game.md`](guides/running-the-game.md) | Running the game safely for measurements and captures (Wine/Proton, NVIDIA) |
| [`guides/gpu-debugging.md`](guides/gpu-debugging.md) | Debugging a live backend: per-run measures, stencil tagging, one-shader GPU printf, validation under Wine, crash register describing |
| [`../tools/game-probe/README.md`](../tools/game-probe/README.md) | The logging patch for the fork and what it records |
| [`../tools/game-case/README.md`](../tools/game-case/README.md) | Turning captures into replayable cases |

## Evidence and history

| Folder | What it holds |
|---|---|
| [`hardware/`](hardware/) | `vkprobe` and rig output from real machines (RTX 5070, lavapipe, Wine) |
| [`history/`](history/) | Full working logs of earlier sessions. Long; search rather than read |
