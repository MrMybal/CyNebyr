# CyNebyr — Plan d'Architecture & Spécification Complète

> **Document de référence & brief d'implémentation** destiné à guider le développement complet de **CyNebyr** (Moteur VFX GPU Slang & CPU SIMD de **Cyngine**, inspiré de **Unreal Niagara**), **100 % standalone de base** et conçu pour se brancher nativement dans **`Cyveyl`** via `IRenderExtension` & `FrameBlackboard`.

---

## 1. Vision & Positionnement dans l'écosystème Cyngine

**CyNebyr** est un moteur VFX **C++20 + Slang standalone (licence MIT)** reposant sur un principe clé :

> **Un seul graphe de modules VFX (`Spawn`, `Update`, `Forces`, `Noise`, `Collision`, `Events`, `Render`) capable de compiler directement en Compute Shader Slang natif sur GPU (100k → 10M particules, fluides 2D/3D) *OU* de tourner sur un simulateur CPU SIMD déterministe (gameplay, collisions `Cyphys`, événements `CyPhonyr`/`CyOrbe`, tests headless) — et en mode Hybride CPU ↔ GPU.**

* **Découplage total & Indépendance de démarrage** :
  * **`CyNebyr::Core`** + **`CyNebyr::GpuShaders`** compilent et passent 100 % de leurs tests **immédiatement** sans attendre que `Cyveyl`, `Cyphys`, `Cyprisme`, `CyPhonyr` ou `CyKive` soient terminés !
  * **`CyNebyr::CyveylExtension`** *(cible optionnelle, `OFF` par défaut)* se branche ensuite en quelques fichiers sur `cyveyl::IRenderExtension` et `cyveyl::FrameBlackboard` (`PreCullCompute`, `GeometryOpaque`, `PreRayTrace`, `TransparentAndVolumetric`) **sans jamais créer un second device Vulkan**.
* **Les 5 types de rendus VFX natifs** :
  1. **Sprites / Billboards / Flipbooks** *(soft-particles, motion-vector blending)*
  2. **Ribbons / Trails / Beams** *(traînées de réacteurs, sabres, éclairs procéduraux en Compute Slang)*
  3. **Mesh Particles** *(Meshlets `Cyprisme`, option d'injection dans le TLAS Path Tracing de `Cyveyl`)*
  4. **Light / Emissive Particles** *(liste compacte de lumières alimentant **ReSTIR DI** dans `Cyveyl`)*
  5. **Volumes / Fluides 2D & 3D** *(fumée, feu, explosions, plasma, nébuleuses ray-marchés)*

---

## 2. Standards d'ingénierie (alignés sur `CyDSP`, `Cyveyl` & `CyFold`)

* **Langage & Build** : CMake **3.24+**, **C++20** + **Slang**, bibliothèques statiques portables exportées via `find_package(CyNebyr CONFIG REQUIRED)`.
* **Plateformes cibles** : Windows x64, Linux x64, macOS (ARM64/x64), Android ARM64.
* **Zéro dépendance externe dans `CyNebyr::Core`** : graphe VFX, compilateur Slang codegen, simulateur CPU SIMD, fluides CPU de référence et format autonome `.cynebyr` en C++20 pur (zéro téléchargement réseau au configure CMake). Seul `volk` (vendored) est utilisé dans le runner de tests GPU optionnel `CyNebyr::VulkanRunner`.
* **Portabilité SIMD** :
  * **Interdiction** de `-march=native` global et de `-ffast-math` / `/fp:fast`.
  * **Dispatch runtime** (`automatic`, `scalar`, `sse2`, `avx2`, `avx512`, `neon`, `sve`) dans `src/simd/`, avec parité vérifiée SIMD vs Scalar.
* **Zéro allocation sur la boucle chaude CPU (`step()`)** : pools SoA alignés 64B préalloués + `FrameAllocator`.
* **Déterminisme** : PRNG stateless déterministe (PCG32 par `(emitterSeed, particleId, tick)`) garantissant un rendu reproductible sur CPU et cohérent sur GPU.
* **Validation opt-in** : `CYNEBYR_BUILD_TESTS`, `CYNEBYR_BUILD_GPU_TESTS`, `CYNEBYR_BUILD_MEASUREMENTS`, `CYNEBYR_SANITIZE_ADDRESS` (OFF par défaut).
* **Licence** : MIT, Copyright © 2026 MrMybal CyberAlien.

---

## 3. Architecture des Cibles CMake & Arborescence

### 3.1 Cibles exportées
| Cible CMake | Rôle | Dépendances |
| --- | --- | --- |
| `CyNebyr::Core` | Modèle `VfxSystem`/`VfxEmitter`/`VfxModuleGraph`, **Compilateur Graphe → Slang (`SlangCodegen`)**, Simulateur **CPU SIMD** (SoA), Fluides 2D/3D CPU de référence, LWC + Floating Origin, LOD & Budgets, interfaces `IVfxPhysicsCollision`/`IVfxEventSink`/`IVfxAssetCodec`, format `.cynebyr` autonome. | Aucune (STL C++20) |
| `CyNebyr::GpuShaders` | Bibliothèque de shaders Slang (`CyNebyrShared.slang`, runtime GPU freelist/compactage, forces/curl-noise, collisions Depth/RayQuery, fluides 2D/3D, ribbons, renderers) + export `CyNebyr_SHADERS_DIR`. | `CyNebyr::Core` |
| `CyNebyr::VulkanRunner` *(opt-in tests/bench GPU)* | Runner Vulkan 1.3 headless minimal pour compiler/exécuter les shaders Slang générés et valider **parité CPU vs GPU** + 0 erreur Validation Layers. | `CyNebyr::GpuShaders`, `volk` (vendored) |
| `CyNebyr::CyveylExtension` *(opt-in, OFF par défaut)* | Implémente `cyveyl::IRenderExtension` pour injecter toutes les passes Compute/Fluides/Rendu dans le `RenderGraph` de **`Cyveyl`** via `FrameBlackboard`. | `CyNebyr::GpuShaders`, `Cyveyl::Core` |
| `CyNebyr::CyNebyr` | Cible principale (`Core` + `GpuShaders`). | — |

### 3.2 Arborescence du dépôt
```text
CyNebyr/
├── CMakeLists.txt
├── CMakePresets.json
├── LICENSE
├── README.md
├── README.fr.md
├── VERSION.md
├── .clang-format
├── .gitignore
├── cmake/
│   ├── CyNebyrConfig.cmake.in
│   ├── SimdTargets.cmake
│   ├── SlangShaders.cmake
│   └── toolchains/
├── docs/
│   ├── Architecture.md
│   ├── GraphAndSlangCodegen.md        # Modèle de modules, attributs dynamiques, génération .slang
│   ├── CpuGpuHybridSimulation.md      # CPU SIMD, GPU freelist/indirect, GPU->GPU & GPU->CPU events
│   ├── FluidAndVolumetricSim.md       # Grilles Eulerian 2D/3D, fumée, feu, advection particules
│   ├── CyveylIntegration.md           # Branchement IRenderExtension, FrameBlackboard, ReSTIR DI, TLAS
│   ├── ConsumerHandoff.md             # Contrat prêt pour Cyveyl, Cyphys, CyPhonyr, CyOrbe, CyGameSDK
│   └── Validation.md
├── include/
│   └── cynebyr/
│       ├── CyNebyr.h                  # Umbrella header
│       ├── core/
│       │   ├── Cpu.h                  # Dispatch SIMD runtime
│       │   ├── FrameAllocator.h
│       │   ├── Hash.h                 # SystemId / EmitterId / AttrId 64-bit + PRNG PCG32 déterministe
│       │   ├── JobSystem.h            # IJobSystem injectable + pool par défaut
│       │   ├── Status.h
│       │   ├── Types.h                # WorldPos (double3), Vec3, SimTarget (Cpu/Gpu/Hybrid), RenderType
│       │   └── Version.h
│       ├── shared/
│       │   ├── GpuCommon.h            # Macros compatibilité C++20 <-> Slang
│       │   ├── GpuEmitterDesc.h       # Descripteurs émetteurs, freelist, indirect args (align 16B)
│       │   ├── GpuEventDesc.h         # GpuVfxEvent (GPU->GPU spawn & GPU->CPU readback)
│       │   └── GpuFluidDesc.h         # Descripteurs grilles fluides 2D/3D & rendu volumétrique
│       ├── graph/
│       │   ├── AttributeLayout.h      # Schéma dynamique SoA des attributs particules (align 16B)
│       │   ├── CurvesAndNoise.h       # Courbes clés, gradients couleur, Simplex/CurlNoise, VectorField3D
│       │   ├── VfxModules.h           # Modules Spawn, Update, Forces, Vortex, Collision, Event, Render
│       │   ├── VfxEmitter.h           # Paramètres émetteur, timelines, bursts, LOD, SimTarget
│       │   └── VfxSystem.h            # Système multi-émetteurs + paramètres exposés au gameplay
│       ├── compiler/
│       │   ├── GraphValidator.h       # Vérification types, cycles, dead-code, calcul layout SoA
│       │   └── SlangCodegen.h         # Générateur de Compute Shaders .slang spécialisés par émetteur!
│       ├── cpu/
│       │   ├── CpuParticleSim.h       # Simulateur CPU SIMD (SoA 64B, déterministe, zéro alloc)
│       │   ├── CpuRibbonBuilder.h     # Construction de rubans/trails côté CPU
│       │   ├── PhysicsCollisionHook.h # Interface agnostique IVfxPhysicsCollision (pour Cyphys)
│       │   └── EventSink.h            # Interface IVfxEventSink (audio CyPhonyr / gameplay CyOrbe)
│       ├── fluid/
│       │   ├── FluidGridDesc.h        # Config grille 2D/3D (résolution, vorticité, dissipation, feu)
│       │   └── CpuFluidSim.h          # Solveur Eulerian 2D/3D de référence CPU (tests & parité GPU)
│       ├── runtime/
│       │   ├── VfxWorld.h             # Façade principale (instances LWC, Floating Origin, LOD, budgets)
│       │   └── AssetCodec.h           # Format autonome .cynebyr + interface IVfxAssetCodec (futur CyKive)
│       └── integration/
│           └── CyveylVfxExtension.h   # Cible optionnelle CyNebyr::CyveylExtension (IRenderExtension)
├── shaders/
│   └── cynebyr/
│       ├── CyNebyrShared.slang        # Importe include/cynebyr/shared/*
│       ├── ParticleRuntime.slang      # Freelist atomique GPU, spawn, kill, compaction, indirect args
│       ├── ForcesAndNoise.slang       # Gravité, drag, vortex, attracteurs, CurlNoise 3D, VectorField
│       ├── GpuCollisions.slang        # Collisions Depth/Hi-Z + normales G-Buffer + VK_KHR_ray_query
│       ├── GpuEvents.slang            # Émission/consommation GPU->GPU & buffer readback GPU->CPU
│       ├── FluidGrid2D3D.slang        # Advection semi-Lagrangienne, vorticité, Jacobi pression, combustion
│       ├── RibbonBuilder.slang        # Génération géométrie ribbons/trails/beams en Compute
│       ├── SpriteRender.slang         # Billboards, flipbooks + motion vectors, soft-particles
│       ├── MeshParticleRender.slang   # Instancing Meshlets Cyprisme + export TLAS/Light ReSTIR
│       └── VolumeRaymarch.slang       # Raymarching grilles 3D fumée/feu/nébuleuses
├── src/
│   ├── core/
│   ├── graph/
│   ├── compiler/
│   ├── cpu/
│   ├── fluid/
│   ├── runtime/
│   ├── integration/
│   └── simd/                          # Scalar.cpp, Avx2.cpp, Avx512.cpp, Neon.cpp
├── examples/
│   ├── CpuSparksAndPhysicsAudio.cpp
│   ├── SlangCodegenInspector.cpp
│   ├── FluidSmokeAndFireSim.cpp
│   └── CyveylExtensionBootstrap.cpp
├── tests/
│   ├── Contracts.cpp                  # Alignement 16B C++<->Slang, AttributeLayout, PRNG déterministe
│   ├── CpuSimAndSimdRegression.cpp    # Parité AVX2/AVX-512/NEON vs Scalar, 0 alloc, déterminisme, Events
│   ├── SlangCodegenRegression.cpp     # Génération .slang propre + compilation réelle via slangc si présent
│   ├── FluidSimRegression.cpp         # Stabilité Navier-Stokes 2D/3D (zéro NaN, divergence maîtrisée)
│   ├── GpuParityRegression.cpp        # Vulkan headless: GPU Slang == CPU SIMD + GPU->GPU events + 0 VL errors
│   └── Measurements.cpp               # 1M particules GPU ms/frame + 50k particules CPU SIMD + fluid 64^3
├── scripts/
│   ├── build.py
│   ├── validate.py
│   ├── verify_simd.py
│   └── build_android.py
└── third_party/
    ├── manifest.json                  # volk uniquement si CYNEBYR_BUILD_GPU_TESTS=ON
    └── licenses/
```

---

## 4. Spécifications Techniques Clés

### 4.1 Compilateur de Graphe VFX → Slang (`compiler/SlangCodegen.h`)
* Un artiste ou un outil (`CyGameSDK` / `CyUI` node graph) assemble un `VfxEmitter` à partir de modules typés (`SpawnRate`, `SpawnBurst`, `InitSphere/Cone/MeshSurface`, `Gravity`, `Drag`, `CurlNoise3D`, `Vortex`, `PointAttractor`, `CurveSizeOverLife`, `GradientColorOverLife`, `DepthCollision`, `RayQueryCollision`, `EmitEventOnDeath`, `SampleFluidVelocity`, `BindSprite/Ribbon/Mesh/Light/Volume`).
* **`GraphValidator`** calcule automatiquement le **`AttributeLayout` minimal** (n'alloue pas `Rotation` ou `RibbonId` si l'émetteur n'en a pas besoin → économie massive de bande passante VRAM !).
* **`SlangCodegen`** émet un Compute Shader `.slang` **spécialisé** qui importe `CyNebyrShared.slang` + `ParticleRuntime.slang` + `ForcesAndNoise.slang` et inline exactement les modules de cet émetteur :
  * **Zéro branchement dynamique / zéro VM lente sur GPU** → vitesse maximale !
  * **Hot-Reload live** : modifier un paramètre scalaire/courbe ne recompile rien (simple mise à jour de buffer uniforme) ; modifier la topologie du graphe régénère le `.slang` et le recompile en quelques millisecondes via `libslang` dans `Cyveyl`.

### 4.2 Modes d'Exécution : `Gpu`, `Cpu`, et `Hybrid`
* **`SimTarget::Gpu`** : 100k → 10M particules simulées intégralement en Compute Shader Slang (freelist atomique, compaction vivants, indirect draw, collisions Depth/Hi-Z & `VK_KHR_ray_query`, événements GPU → GPU).
* **`SimTarget::Cpu`** : simulateur **SoA SIMD (`AVX2` / `AVX-512` / `NEON`)** multithreadé sur `IJobSystem`, zéro allocation dans `step()`, déterministe, connecté à `IVfxPhysicsCollision` (`Cyphys`) et `IVfxEventSink` (`CyPhonyr` audio / `CyOrbe` gameplay).
* **`SimTarget::Hybrid`** : gestion des timelines/bursts/LWC/LOD sur CPU + simulation de masse sur GPU + *Event Readback* borné (ex. max 16–32 impacts majeurs/frame remontés vers `CyPhonyr` sans stall GPU grâce à un ring-buffer asynchrone à N frames de latence !).

### 4.3 Fluides, Fumée & Feu 2D/3D (`FluidGrid2D3D.slang`)
* Solveur Eulerian sur grille locale attachée à l'émetteur (2D `128²–512²` ou 3D `32³–128³`) :
  * Injection de densité, vélocité, température et carburant (*fuel*).
  * Advection semi-Lagrangienne + MacCormack optionnel, confinement de vorticité (*vorticity confinement* pour de beaux volutes de fumée !), projection de pression (Jacobi / Red-Black) et modèle de combustion (température → émission corps noir *blackbody* pour un feu photoréaliste).
  * **Couplage bidirectionnel** : les particules de `CyNebyr` peuvent échantillonner le champ de vélocité 3D du fluide (étincelles emportées par la fumée !), et le volume 3D est rendu par `VolumeRaymarch.slang` dans `Cyveyl`.

### 4.4 LWC (`double3`), Floating Origin & LOD VFX
* Chaque instance de `VfxSystem` possède une `WorldPos` (`double3`).
* En espace local (`LocalSpace`), les particules restent toujours centrées autour de `(0, 0, 0)` en `float3`.
* En espace monde (`WorldSpace`), `VfxWorld` applique un **offset delta de Floating Origin (`float3`)** aux particules vivantes dès que la caméra se décale — zéro perte de précision même à 100 millions de km !
* **LOD & Budgets** : réduction progressive du `spawnRate` selon la distance caméra, désactivation des collisions RT/fluides 3D à grande distance, et culling hors frustum configurable (`Pause`, `TickLowRate`, `Kill`).

---

## 5. Feuille de Route par Jalons (Exécution Séquentielle)

Chaque jalon doit compiler sans warnings critiques (`/W4` / `-Wall -Wextra`) et passer tous ses tests avant d'entamer le suivant.

### Jalon 0 — Socle Projet, Modèle de Graphe, PRNG Déterministe & Format `.cynebyr`
* [ ] Initialiser le dépôt (`LICENSE` MIT © 2026 MrMybal CyberAlien, `CMakeLists.txt`, `CMakePresets.json`, export `CyNebyrConfig.cmake`, `SimdTargets.cmake`, `SlangShaders.cmake`).
* [ ] Implémenter `core/` (`Cpu.h`, `FrameAllocator.h`, `Hash.h` + PCG32, `JobSystem.h`, `Types.h`), `shared/` (`GpuCommon.h`, `GpuEmitterDesc.h`, `GpuEventDesc.h`, `GpuFluidDesc.h`), `graph/` (`AttributeLayout`, `CurvesAndNoise`, `VfxModules`, `VfxEmitter`, `VfxSystem`), `runtime/AssetCodec.h`.
* **Validation** : `Contracts.cpp` (`static_assert` 16B C++ ↔ Slang, déterminisme PRNG, round-trip `.cynebyr`).

### Jalon 1 — Simulateur **CPU SIMD**, Ribbons CPU, Collisions & Événements Gameplay
* [ ] Implémenter `cpu/CpuParticleSim.h` (SoA aligné 64B, modules Spawn/Update/Forces/Vortex/CurlNoise/VectorField/Curves, événements `OnSpawn`/`OnCollision`/`OnDeath` → `IVfxEventSink`, `IVfxPhysicsCollision`), `cpu/CpuRibbonBuilder.h`, `runtime/VfxWorld.h` (LWC + Floating Origin + LOD), et kernels `src/simd/` (`Scalar/Avx2/Avx512/Neon`).
* **Validation** : `CpuSimAndSimdRegression.cpp` (parité AVX2/AVX-512/NEON vs Scalar, déterminisme 1 thread == N threads, preuve **0 allocation dans `step()`**, test événements & Floating Origin à `10^8` km).

### Jalon 2 — **Compilateur de Graphe → Slang (`SlangCodegen`)** & Bibliothèque `CyNebyr::GpuShaders`
* [ ] Implémenter `compiler/GraphValidator.h` & `compiler/SlangCodegen.h` (génération de Compute Shaders `.slang` spécialisés propres et lisibles).
* [ ] Écrire `shaders/cynebyr/` (`CyNebyrShared`, `ParticleRuntime`, `ForcesAndNoise`, `GpuCollisions`, `GpuEvents`, `RibbonBuilder`, `SpriteRender`, `MeshParticleRender`, `VolumeRaymarch`).
* **Validation** : `SlangCodegenRegression.cpp` (génération pour plusieurs graphes complexes + validation réelle de compilation SPIR-V via `slangc` si présent sur la machine).

### Jalon 3 — Simulateur de Fluides / Fumée / Feu 2D & 3D (CPU + Slang)
* [ ] Implémenter `fluid/FluidGridDesc.h`, `fluid/CpuFluidSim.h` (référence CPU) et `shaders/cynebyr/FluidGrid2D3D.slang` (advection, vorticité, Jacobi pression, combustion blackbody, couplage fluide → particules).
* **Validation** : `FluidSimRegression.cpp` (conservation de stabilité sur 500 frames, zéro NaN/Inf, divergence contrôlée, advection particules dans le champ de vitesse).

### Jalon 4 — Validation GPU Headless (`CyNebyr::VulkanRunner`) & Parité CPU == GPU
* [ ] Implémenter `CyNebyr::VulkanRunner` *(opt-in tests/bench GPU, `volk` vendored)* pour exécuter en Vulkan 1.3 headless les shaders `.slang` générés par `SlangCodegen`, les GPU→GPU Events et `FluidGrid2D3D.slang`.
* **Validation** : `GpuParityRegression.cpp` (**positions/vélocités GPU cohérentes avec CPU SIMD**, événements GPU→GPU fonctionnels, **0 erreur Vulkan Validation Layers**).

### Jalon 5 — Extension **`Cyveyl`**, Benchmarks & Handoff **Cyngine**
* [ ] Préparer la cible optionnelle `CyNebyr::CyveylExtension` (`CYNEBYR_ENABLE_CYVEYL=OFF` par défaut, auto-activable dès que `../Cyveyl/build/install` est présent) implémentant `cyveyl::IRenderExtension` (`PreCullCompute`, `GeometryOpaque`, `PreRayTrace`, `TransparentAndVolumetric`) + lecture `FrameBlackboard` + export Light Particles pour ReSTIR DI.
* [ ] Implémenter `tests/Measurements.cpp` (1M particules GPU ms/frame + 50k particules CPU SIMD + grille fluide `64³`), `scripts/build.py`, `scripts/validate.py`, `scripts/verify_simd.py`, `scripts/build_android.py`, les 4 exemples et `docs/ConsumerHandoff.md`.

---

## 6. Consignes Opérationnelles pour l'Agent d'Implémentation

1. **Un seul graphe → GPU Slang ET CPU SIMD** : ne jamais coder deux systèmes VFX divergents ; `VfxSystem`/`VfxEmitter` est la source unique compilée vers `.slang` pour le GPU et évaluée en SoA SIMD sur CPU.
2. **Zéro dépendance obligatoire** : `CyNebyr::Core` compile et passe tous ses tests CPU + codegen sans `Cyveyl`, sans `Cyphys`, sans `CyKive` et sans Vulkan.
3. **Intégration propre dans `Cyveyl`** : `CyNebyr::CyveylExtension` ne crée **jamais** de `VkDevice` ; elle passe exclusivement par `cyveyl::IRenderExtension` et `cyveyl::FrameBlackboard`.
4. **Zéro allocation dans `step()`** et **0 erreur Vulkan Validation Layers** sur tous les tests GPU.
5. **Avancer jalon par jalon** : compiler sans warnings critiques (`/W4` / `-Wall -Wextra`) et passer 100 % des tests du jalon `N` avant d'ouvrir le jalon `N+1`.
