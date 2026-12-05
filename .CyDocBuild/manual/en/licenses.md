---
id: licenses
title: Licenses and components
description: Identify the application license and the scope of native, optional and documentation dependencies.
section: Reference
parent: overview
order: 100
revision: 3
---

## Application {#application}

CyNebyr uses the MIT License, copyright © 2026 MrMybal CyberAlien. Preserve its
copyright and permission notice when redistributing the software. The complete
text is shipped in the source `LICENSE` and this manual's
`DocData/licenses/CyNebyr.LICENSE.txt`.

## Components {#components}

| Library · source | License · terms | Use / scope |
| --- | --- | --- |
| [CySokl](https://github.com/MrMybal/CySokl) | MIT, see its distributed LICENSE | Required base types, hashing, CPU detection |
| [CySkalyr](https://github.com/MrMybal/CySkalyr) | MIT, see its distributed LICENSE | Required mathematics and coordinate types |
| [Cyveyl](https://github.com/MrMybal/Cyveyl) | MIT, see its distributed LICENSE and dependency notices | Optional renderer integration |
| [volk](https://github.com/zeux/volk) | MIT | Vendored optional headless Vulkan runner |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | Apache-2.0 OR MIT | Vendored optional Vulkan API headers |
| [Slang](https://github.com/shader-slang/slang) | Apache-2.0 WITH LLVM-exception; retain its bundled third-party notices | Optional external shader compiler, not bundled by CyNebyr |
| [CyDoc 0.2.0](https://github.com/MrMybal/CyDoc/tree/v0.2.0) | MIT | This documentation reader and its generation toolchain |
| [CyInsightLib 0.1.1](https://github.com/MrMybal/CyInsightLib/tree/v0.1.1) | MIT | Optional shared runtime for CyNebyr instrumentation |
| [marked](https://github.com/markedjs/marked) | MIT | Build-time Markdown compilation |
| [Prism](https://github.com/PrismJS/prism) | MIT | Build-time syntax highlighting |
| [esbuild](https://github.com/evanw/esbuild) | MIT | Build-time reader bundling |

`third_party/manifest.json` identifies the exact vendored revisions and files.
Its complete notices remain under `third_party/licenses/`. Preserve the notices
of separately installed dependencies and optional renderer packages. The table
is an index, not a replacement for their complete terms. The CyDoc license does
not determine CyNebyr's license.
