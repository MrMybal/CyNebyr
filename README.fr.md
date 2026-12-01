# CyNebyr

[English](README.md)

**CyNebyr** est le moteur VFX de **Cyngine** : un seul graphe VFX, compilé en **Compute Shader
Slang** spécialisé par émetteur *ou* simulé par un **simulateur CPU SIMD déterministe** — ou les
deux (Hybride) — avec **fumée, feu et explosions 2D/3D**, positions LWC (double) et Floating Origin,
LOD / budgets, et une extension native optionnelle pour le moteur de rendu **Cyveyl**.

Licence MIT — Copyright © 2026 MrMybal CyberAlien.

## Points clés

* **Un graphe, trois cibles** — `SimTarget::Gpu` (Slang généré, aucun interpréteur GPU),
  `SimTarget::Cpu` (SoA SIMD : scalar / SSE2 / AVX2 / AVX-512 / NEON / SVE, dispatch runtime,
  bit-exact entre niveaux), `SimTarget::Hybrid` (timeline CPU + simulation GPU + readback
  asynchrone borné des événements GPU→CPU).
* **36 modules typés** : spawn (taux, bursts, depuis événements), init (sphère, cône, boîte, surface
  de mesh, vitesse, durée de vie, couleur, taille, rotation, ruban), forces (gravité, traînée/vent,
  curl noise, vortex, attracteur, champ vectoriel, couplage fluide), courbes/gradients, volumes de
  destruction, collisions (plans, depth buffer + Hi-Z, `VK_KHR_ray_query`, moteur physique),
  événements, rendus (sprites, rubans, meshes + TLAS, particules lumineuses pour ReSTIR DI, volumes).
* **GraphValidator** (écritures mortes, cycles, lectures par défaut, règles GPU) + **layout SoA minimal**.
* **Déterministe** : PCG32 sans état indexé par `(seed, particleId, tick, stream)` ; 1 thread == N
  threads ; CPU == GPU à 5·10⁻⁷ m (médiane) sur la suite de parité.
* **Zéro allocation** dans `CpuParticleSim::step()`, `CpuFluidSim::step()`, `VfxWorld::tick()`.
* **Fluides eulériens 2D/3D** (advection, MacCormack, confinement de vorticité, pression Jacobi,
  combustion avec émission corps noir), référence CPU == `FluidGrid2D3D.slang` (5·10⁻⁶ L2 rel.).
* **Interfaces pour l'écosystème** : `IVfxPhysicsCollision` (Cyphys), `IVfxEventSink`
  (CyPhonyr / CyOrbe), `IVfxAssetCodec` (CyKive), `IJobSystem` (tout ordonnanceur).
* **Repère et unité de Cyngine** : +X en avant, +Y à droite, +Z en haut, main gauche, 1 unité = 1 cm
  ([docs/FrameAndUnits.md](docs/FrameAndUnits.md) : table des unités, conversion depuis l'ancien repère).
* **Autonome** : `CyNebyr::Core` est en C++20 et ne dépend que des bibliothèques de base de Cyngine
  (CySokl, CySkalyr) : sans Vulkan, Cyveyl, Cyphys, Cyprisme, CyKive, et la configuration ne
  télécharge jamais rien.

## Compilation

Prérequis : CMake ≥ 3.24, compilateur C++20 (MSVC 2022, Clang, GCC), les paquets installés
**CySokl ≥ 0.2** et **CySkalyr ≥ 0.10**, tous deux statiques ou tous deux partagés :
`CMAKE_PREFIX_PATH` (ou `CySokl_DIR` / `CySkalyr_DIR`, obligatoires avec le NDK Android) ; à défaut,
les préfixes statiques des dépôts voisins (`../CySokl/build/install[-linux]`,
`../CySkalyr/build/install[-linux]`) sont essayés. Optionnel : `slangc`
(`CYNEBYR_SLANG_DIR` / `SLANG_DIR` / `VULKAN_SDK`) pour la validation SPIR-V, un pilote Vulkan 1.3
pour les suites GPU, `VK_LAYER_KHRONOS_validation` (`CYNEBYR_VK_LAYER_PATH`).

```bash
cmake --preset windows-x64-tests -DCYNEBYR_SLANG_DIR=<slang>
cmake --build --preset windows-x64-tests
ctest --preset windows-x64-tests
# Parité GPU + mesures (Vulkan headless, validation layers)
cmake --preset windows-x64-gpu -DCYNEBYR_SLANG_DIR=<slang> -DCYNEBYR_VK_LAYER_PATH=<dir> -DCYNEBYR_REQUIRE_VALIDATION_LAYERS=ON
# Extension Cyveyl
cmake -B build/cyveyl -DCYNEBYR_ENABLE_CYVEYL=ON -DCYNEBYR_BUILD_TESTS=ON
```

Scripts : `scripts/build.py`, `scripts/validate.py` (build + tests + installation + consommateur),
`scripts/verify_simd.py`, `scripts/build_android.py` (API 28 ; `--shared` pour les préfixes partagés de
CySokl / CySkalyr, `--run-tests` pour lancer les suites et les empreintes sur un appareil branché).
`cynebyr_fingerprints` compare chaque résultat observable à `tests/data/fingerprints.txt`, le même sur
toutes les plateformes.

## Utilisation

```cmake
find_package(CyNebyr CONFIG REQUIRED)
target_link_libraries(jeu PRIVATE CyNebyr::CyNebyr)        # Core + GpuShaders
# ${CyNebyr_SHADERS_DIR} / ${CyNebyr_SLANG_INCLUDE_DIRS} -> chemins d'include slangc / libslang
```

## Documentation

[Architecture](docs/Architecture.md) · [Graphe & codegen Slang](docs/GraphAndSlangCodegen.md) ·
[CPU / GPU / Hybride](docs/CpuGpuHybridSimulation.md) · [Fluides](docs/FluidAndVolumetricSim.md) ·
[Intégration Cyveyl](docs/CyveylIntegration.md) · [Validation](docs/Validation.md) ·
[Handoff consommateurs](docs/ConsumerHandoff.md) · [Plan d'exécution](docs/ExecutionPlan.md)
