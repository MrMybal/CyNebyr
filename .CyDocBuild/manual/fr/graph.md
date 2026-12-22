---
id: graph
title: Graphe et génération Slang
description: Assembler les modules typés, diagnostiquer un graphe et distinguer valeurs et topologie.
section: Référence
parent: overview
order: 30
sourceRevision: 2
---

## Construire un graphe {#modules}

Un `VfxSystem` possède des émetteurs et des grilles fluides. Chaque `VfxEmitter`
contient un `VfxModuleGraph` ordonné. Les modules s'exécutent en six étapes ; leur
ordre d'insertion est conservé dans chaque étape. La liste des modules et leurs
champs exposés par réflexion sont déclarés dans `cynebyr/graph/VfxModules.h`.

| Étape | Modules |
| --- | --- |
| Spawn | `SpawnRate`, `SpawnBurst`, `SpawnFromEvents` |
| Init | `InitSphere`, `InitCone`, `InitBox`, `InitMeshSurface`, `InitVelocity`, `InitLifetime`, `InitColor`, `InitSize`, `InitRotation`, `InitRibbon` |
| Update | `Gravity`, `Drag`, `CurlNoise3D`, `Vortex`, `PointAttractor`, `VectorField`, `SampleFluidVelocity`, `UpdateRotation`, `CurveSizeOverLife`, `GradientColorOverLife`, `KillBox` |
| Collision | `PlaneCollision`, `DepthCollision`, `RayQueryCollision`, `PhysicsCollision` |
| Event | `EmitEventOnSpawn`, `EmitEventOnDeath`, `EmitEventOnCollision` |
| Render | `BindSprite`, `BindRibbon`, `BindMesh`, `BindLight`, `BindVolume` |

Chaque module déclare les attributs qu'il lit et écrit. Le stockage SoA minimal
contient toujours Position, Velocity, Age, Lifetime et ParticleId, puis les
attributs supplémentaires écrits par le graphe. La réflexion pilote aussi la
sérialisation des assets, les liaisons de paramètres et le rangement des données GPU.

`BindSprite::blend` et `BindRibbon::blend` valent `kBlendAdditive` (ajoute sa lumière) ou
`kBlendAlpha` (cache ce qui est derrière). `materialId` et `meshId` sont des numéros pour
lesquels le moteur de rendu a une texture et des triangles : voir
l'[intégration](doc:integration#renderer).

## Valider avant l'exécution {#validation}

`validateEmitter()` et `validateSystem()` produisent des diagnostics à codes
stables. Corriger les erreurs avant de compiler ou d'exécuter un effet. Quelques
codes utiles :

| Diagnostic | Action |
| --- | --- |
| `dead-write` | Vérifier si une initialisation ultérieure écrase la valeur avant sa lecture |
| `default-read` | Initialiser l'attribut ou employer volontairement sa valeur par défaut |
| `event-cycle` | Supprimer le cycle entre émetteurs pilotés par événements |
| `unknown-event-source` | Corriger le nom de l'émetteur source |
| `missing-parent-event` | Activer l'événement sur l'émetteur source |
| `unknown-fluid` | Ajouter ou renommer la grille fluide référencée |
| `axis-not-unit` | Normaliser l'axe du module |
| `bad-binding` | Vérifier le paramètre exposé, l'indice du module et le nom du champ |

## Générer un shader {#generation}

Inclure `cynebyr/compiler/SlangCodegen.h` ou l'en-tête général :

```cpp
cynebyr::GeneratedEmitterShader shader;
const auto status = cynebyr::SlangCodegen().generate(
    effect.emitters()[0], &effect, 0, shader);
if (!status) return 1;
```

Le résultat contient les sources, le stockage, les emplacements des paramètres,
les liaisons, les points d'entrée et les capacités nécessaires. Compiler les points
d'entrée annoncés avec `slangc` ou le ShaderSystem hôte. Ajouter les
`CyNebyr_SLANG_INCLUDE_DIRS` installés aux chemins d'inclusion. Le compilateur
produit des fonctions spécialisées de mise à jour et de création ; le GPU
n'interprète pas le graphe à l'exécution.

`ShaderBindingModel::DescriptorSets` utilise le jeu de descripteurs 0 et
`CYN_BINDING_*`. `CyveylBindless` utilise le tas global Cyveyl et un bloc de
constantes poussées `GpuBindlessTable` de 96 octets. Choisir le modèle adapté au
backend hôte.

## Modifier les valeurs sans recompiler {#parameters}

`buildParamLayout()` détermine le rangement et `packParams()` place les valeurs
actuelles dans des emplacements float4 et un tampon auxiliaire. Modifier des
valeurs ou paramètres de jeu nécessite une mise à jour du tampon. Modifier
l'ordre des modules, le nombre de clés des courbes, les rendus ou les attributs
change la topologie et impose une régénération. Comparer `computeTopologyHash()`
pour déterminer si les pipelines peuvent être réutilisés.

`examples/SlangCodegenInspector.cpp` illustre l'examen d'un asset `.cynebyr`, de
ses données et de ses points d'entrée. Le chapitre
[assets et API publiques](doc:api#assets) décrit le format binaire.
