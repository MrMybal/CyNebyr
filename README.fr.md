<table width="100%">
  <tr>
    <td width="300" align="left" valign="top">
      <a href="Documentation/Documentation.html#/fr/overview">Manuel</a><br>
      <a href="https://github.com/MrMybal/CyNebyr">Dépôt</a><br><br>
      <sub>README</sub><br>
      <a href="README.md">English</a> · <a href="README.fr.md">Français</a>
    </td>
    <td width="400" align="center" valign="middle">
      <strong>CPU · GPU · Hybride</strong><br>
      <sub>Particules · Fumée · Feu</sub>
    </td>
    <td width="300" align="right" valign="top">
      <p><sub>Licence de la bibliothèque</sub><br><a href="LICENSE"><strong>MIT</strong></a></p>
      <p><sub>Version</sub><br><a href="VERSION.fr.md"><strong>2.0.1</strong></a><br><strong>DISTRIBUTION SOURCE</strong></p>
      <sub>Windows · Linux · Android ARM64</sub>
    </td>
  </tr>
</table>

<h1 align="center">CyNebyr</h1>

Bibliothèque VFX C++20 de Cyngine destinée aux développeurs de moteurs et d'outils.
Construire un graphe de particules typé, l'exécuter sur CPU SIMD déterministe ou
compiler des shaders Slang spécialisés, et le combiner avec de la fumée et du feu
2D/3D. Le moteur hôte fournit le rendu et les services optionnels de physique,
d'audio et d'ECS.

> **2.0.1 · Distribution source**
>
> L'extension de rendu nécessite Cyveyl 2.0.1 ou ultérieur. Consulter les
> [notes de version et limites d'intégration](VERSION.fr.md) et le
> [suivi des problèmes](https://github.com/MrMybal/CyNebyr/issues).

## Ce que vous pouvez construire

Créer des étincelles, traînées, émetteurs secondaires pilotés par événements et
effets volumétriques. `VfxWorld` gère les chronologies, les grandes coordonnées,
les origines flottantes, les LOD et budgets. Utiliser le simulateur CPU, brancher
un backend GPU ou activer l'extension Cyveyl pour dessiner sprites et volumes.
Ce dépôt contient une bibliothèque et des exemples, sans éditeur graphique autonome.

## Fonctionnalités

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
  threads .
* **Zéro allocation** dans `CpuParticleSim::step()`, `CpuFluidSim::step()`, `VfxWorld::tick()`.
* **Fluides eulériens 2D/3D** (advection, MacCormack, confinement de vorticité, pression Jacobi,
  combustion avec émission corps noir), référence CPU == `FluidGrid2D3D.slang`.
* **Interfaces pour l'écosystème** : `IVfxPhysicsCollision` (Cyphys), `IVfxEventSink`
  (CyPhonyr / CyOrbe), `IVfxAssetCodec` (CyKive), `IJobSystem` (tout ordonnanceur).
* **Repère et unité de Cyngine** : +X en avant, +Y à droite, +Z en haut, main gauche, 1 unité = 1 cm
  ([docs/FrameAndUnits.md](docs/FrameAndUnits.md) : table des unités, conversion depuis l'ancien repère).
* **Autonome** : `CyNebyr::Core` est en C++20 et ne dépend que des bibliothèques de base de Cyngine
  (CySokl, CySkalyr) : sans Vulkan, Cyveyl, Cyphys, Cyprisme, CyKive, et la configuration ne
  par défaut ne télécharge rien.

---

## Installation

Compiler les sources et installer le paquet CMake. Le projet comprend des procédures
Windows/MSVC, Ninja portable et Android ARM64. Installer d'abord CMake 3.24+, un
compilateur C++20, **CySokl 0.2+** et **CySkalyr 0.10+**, tous deux statiques ou
tous deux partagés. La compilation CMake par défaut ne télécharge aucune dépendance.

Le [manuel bilingue](Documentation/Documentation.html#/fr/overview) utilise
**CyDoc 0.2.0**. Après clonage ou extraction, ouvrir `Documentation/Documentation.html`
localement en conservant tout le dossier `Documentation/`. GitHub affiche le HTML
sous forme de sources ; le lecteur local ne nécessite ni Node.js ni serveur web.

## Sources, compilation et bibliothèques nécessaires

```sh
git clone https://github.com/MrMybal/CyNebyr.git
cd CyNebyr
cmake --preset windows-x64-tests
cmake --build --preset windows-x64-tests
ctest --preset windows-x64-tests
cmake --install build/windows-x64-tests --config Release --prefix build/install
```

Définir `CMAKE_PREFIX_PATH`, ou `CySokl_DIR` et `CySkalyr_DIR`, vers les paquets
installés. Sinon, CMake essaie les préfixes statiques des dépôts voisins
(`../CySokl/build/install`, `../CySkalyr/build/install`, avec `-linux` sous Linux).

<details>
<summary>Compilations portables et options GPU</summary>

Avec Ninja et un compilateur configuré, utiliser les presets `portable-tests`.
Android utilise `scripts/build_android.py` (API 28 par défaut ; `--shared` pour
les dépendances partagées, `--run-tests` pour un appareil ADB connecté).

La compilation Slang nécessite `slangc` (`CYNEBYR_SLANG_DIR`, `SLANG_DIR` ou
`VULKAN_SDK`). Le preset `windows-x64-gpu` ajoute parité GPU et mesures. Les tests
GPU demandent Vulkan 1.3 ; `CYNEBYR_VK_LAYER_PATH` désigne les couches de validation,
et `CYNEBYR_REQUIRE_VALIDATION_LAYERS=ON` les impose.

| Option CMake | Défaut | Périmètre |
| --- | --- | --- |
| `CYNEBYR_BUILD_TESTS` | OFF | Suites CPU, graphe et fluides |
| `CYNEBYR_BUILD_GPU_TESTS` | OFF | Exécuteur Vulkan et parité GPU |
| `CYNEBYR_BUILD_MEASUREMENTS` | OFF | Exécutable de mesure |
| `CYNEBYR_BUILD_EXAMPLES` | OFF | Exemples |
| `CYNEBYR_TRACE` | OFF | Instrumentation CyInsightLib dans CyNebyr uniquement |
| `CYNEBYR_ENABLE_CYVEYL` | OFF | Extension Cyveyl 2.0.1+ |
| `CYNEBYR_SANITIZE_ADDRESS` | OFF | Sanitizers |

Scripts : `scripts/build.py`, `scripts/validate.py`, `scripts/verify_simd.py`,
`scripts/build_android.py`.

Pour le suivi, voir [Débogage avec CyInsightLib](Documentation/Documentation.html#/fr/tracing).
L'hôte possède la session commune. Le suivi réutilise son runtime partagé ou un
paquet installé ; son recours GitHub optionnel récupère la révision fixée par le
guide. La compilation OFF par défaut n'exige ni en-têtes CyInsightLib, ni runtime,
ni accès réseau.

</details>

### Utiliser le paquet installé

```cmake
find_package(CyNebyr 2.0.1 CONFIG REQUIRED)
target_link_libraries(game PRIVATE CyNebyr::CyNebyr)
```

`CyNebyr_SHADERS_DIR` et `CyNebyr_SLANG_INCLUDE_DIRS` exposent les chemins installés.

```cpp
#include <cynebyr/CyNebyr.h>

cynebyr::VfxSystem effect("Sparks");
cynebyr::VfxEmitter emitter;
emitter.target = cynebyr::SimTarget::Cpu;
emitter.add(cynebyr::SpawnRate{500.0f})
       .add(cynebyr::InitCone{})
       .add(cynebyr::InitLifetime{})
       .add(cynebyr::Gravity{});
effect.addEmitter(emitter);

cynebyr::VfxWorld world;
const auto instance = world.spawn(effect, {0.0, 0.0, 0.0});
world.setCamera({{0.0, -500.0, 170.0}, {}});
world.tick(1.0f / 60.0f);
```

Cet exemple simule des particules CPU ; le rendu nécessite un chemin de dessin hôte.
La caméra utilise des centimètres avec +Z vers le haut. Consulter le
[démarrage rapide complet](Documentation/Documentation.html#/fr/quickstart) et les
[limites d'intégration](Documentation/Documentation.html#/fr/integration).

---

## Licence

CyNebyr utilise la [licence MIT](LICENSE), copyright © 2026 MrMybal CyberAlien.

| Bibliothèque · source | Licence · conditions | Utilisation / périmètre |
| --- | --- | --- |
| [CySokl](https://github.com/MrMybal/CySokl) | [MIT](https://github.com/MrMybal/CySokl/blob/main/LICENSE) | Types de base, hachage et détection CPU requis |
| [CySkalyr](https://github.com/MrMybal/CySkalyr) | [MIT](https://github.com/MrMybal/CySkalyr/blob/main/LICENSE) | Mathématiques requises |
| [Cyveyl](https://github.com/MrMybal/Cyveyl) | [MIT](https://github.com/MrMybal/Cyveyl/blob/main/LICENSE) | Extension de rendu optionnelle ; conserver ses notices de dépendances |
| [volk](https://github.com/zeux/volk) | [MIT](third_party/licenses/volk.LICENSE.md) | Exécuteur Vulkan optionnel, sources incluses |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | [Apache-2.0 OR MIT](third_party/licenses/vulkan-headers.LICENSE.md) | En-têtes Vulkan optionnels, sources incluses |
| [Slang](https://github.com/shader-slang/slang) | [Apache-2.0 WITH LLVM-exception](https://github.com/shader-slang/slang/blob/master/LICENSE) | Compilateur externe optionnel ; conserver ses notices tierces |
| [CyDoc 0.2.0](https://github.com/MrMybal/CyDoc/tree/v0.2.0) | [MIT](Documentation/DocData/licenses/CyDoc.LICENSE.txt) | Lecteur du manuel et génération |
| [CyInsightLib](https://github.com/MrMybal/CyInsightLib) (privé) | [MIT](https://github.com/MrMybal/CyInsightLib/blob/fc67532b4e4d4a848820e537b594ccb003ef3895/LICENSE) | Runtime partagé de suivi optionnel ; `CYNEBYR_TRACE=ON` |
| [marked](https://github.com/markedjs/marked), [Prism](https://github.com/PrismJS/prism), [esbuild](https://github.com/evanw/esbuild) | MIT | Génération documentaire uniquement ; voir les notices installées |

Conserver les notices complètes des dépendances.
[third_party/manifest.json](third_party/manifest.json) répertorie les versions et
fichiers inclus ; ce tableau est un index de leurs conditions et périmètres.

## Références et liens

- [Manuel anglais](Documentation/Documentation.html#/en/overview) · [Manuel français](Documentation/Documentation.html#/fr/overview)
- [Notes de version et limites](VERSION.fr.md)
- [Sources](https://github.com/MrMybal/CyNebyr) · [Suivi des problèmes](https://github.com/MrMybal/CyNebyr/issues)
- [Architecture technique](docs/Architecture.md) · [Intégration des consommateurs](docs/ConsumerHandoff.md)

<details>
<summary><strong>AI Usage</strong></summary>

- [Lecteur et index](Documentation/DocAI.md) — navigation générée du manuel.
- [Intégration des consommateurs](docs/ConsumerHandoff.md) — utiliser la bibliothèque et relier les services.
- [Graphe et compilateur](docs/GraphAndSlangCodegen.md) — modules, shaders et assets.

</details>
