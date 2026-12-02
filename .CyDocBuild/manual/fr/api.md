---
id: api
title: API publiques et assets
description: Retrouver les en-têtes publics, points d'entrée, contrats d'assets et structures GPU.
section: Référence
parent: overview
kind: api
order: 80
sourceRevision: 1
---

## En-têtes et responsabilités {#headers}

Inclure `cynebyr/CyNebyr.h` pour l'API publique de base. Les interfaces Vulkan et
Cyveyl optionnelles possèdent leurs propres en-têtes et cibles CMake.

| En-tête sous `cynebyr/` | Principales interfaces |
| --- | --- |
| `graph/VfxSystem.h` | Système, émetteurs, grilles fluides, paramètres exposés et liaisons |
| `graph/VfxEmitter.h` | Configuration d'émetteur, LOD, chronologie d'émission |
| `graph/VfxModules.h` | Modules typés et réflexion des champs |
| `compiler/GraphValidator.h` | Diagnostics du graphe et stockage minimal des attributs |
| `compiler/SlangCodegen.h` | Génération des shaders, rangement des paramètres et appel Slang hors ligne |
| `runtime/VfxWorld.h` | Instances, caméra, simulation CPU et données d'image GPU |
| `runtime/AssetCodec.h` | Sauvegarde/chargement binaire et codec remplaçable |
| `runtime/EventReadback.h` | Anneau d'événements asynchrones borné |
| `cpu/CpuParticleSim.h` | Simulateur CPU direct et tableaux de particules |
| `fluid/CpuFluidSim.h` | Solveur fluide CPU direct et échantillonnage du champ de vitesse |
| `integration/CyveylVfxExtension.h` | Extension Cyveyl optionnelle |

## Points d'entrée du monde {#world}

Les signatures publiques suivantes utilisent les scalaires CySokl et vecteurs CySkalyr :

```cpp
VfxInstanceHandle spawn(const VfxSystem& system, const cyskalyr::DVec3& position);
bool destroy(VfxInstanceHandle h);
bool setPosition(VfxInstanceHandle h, const cyskalyr::DVec3& position);
Status setParam(VfxInstanceHandle h, std::string_view name, cyskalyr::Vec4 value);
void setCamera(const VfxCamera& camera);
void tick(cysokl::f32 dt);
```

Ces fonctions appartiennent à `cynebyr::VfxWorld`. `spawn()` copie le système,
alloue l'état d'exécution et renvoie un handle ; vérifier `valid()` avant usage.
`destroy()` et `setPosition()` indiquent si le handle a été trouvé. `setParam()`
renvoie un `Status` et met à jour les champs numériques liés. `setCamera()` peut
modifier l'origine flottante ; `tick()` avance la simulation et produit les données GPU.

`stats()` fournit les compteurs du monde ; `emitterInfo()` décrit le LOD,
l'élimination et l'origine de simulation. `cpuSimulator()` et `cpuFluid()`
renvoient des pointeurs pour les instances CPU. `gpuFrames()` et
`gpuFluidFrames()` exposent des spans au backend. Consommer les données d'une
image avant d'avancer à nouveau le monde.

## Format des assets {#assets}

Utiliser `saveVfxSystem()` et `loadVfxSystem()` de `runtime/AssetCodec.h`.
`IVfxAssetCodec` permet un stockage externe. Le format par défaut est petit-boutiste :

```text
"CYNB" | u32 version | u32 flags | u64 FNV-1a(payload) | payload
```

Les enregistrements contiennent un hachage du nom, un type, un nombre d'octets et
des données. Les modules sont stockés par nom et les champs par hachage du nom.
Les enregistrements inconnus peuvent être ignorés. Le format 2 utilise le repère
actuel et les centimètres ; le format 1 est refusé avec `VersionMismatch`. Une
erreur d'intégrité ou de version renvoie un statut sans convertir silencieusement
l'asset. Voir la [migration](doc:frame-units#migration).

## Contrat des structures GPU {#gpu}

| Type partagé | Octets |
| --- | --- |
| `GpuFrameConstants` | 208 |
| `GpuVfxEvent` | 64 |
| `GpuLightParticle` | 32 |
| `GpuTlasInstance` | 64 |
| `GpuFluidGridDesc` | 128 |
| `GpuRenderConstants` | 256 |
| `GpuBindlessTable` | 96 |

Les en-têtes sous `cynebyr/shared/` définissent le contrat C++/Slang. Préserver
l'alignement, l'ordre des champs et les conventions matricielles dans un backend.
Ne pas recopier des types d'implémentation privés chez le consommateur ; utiliser
les déclarations publiques installées.
