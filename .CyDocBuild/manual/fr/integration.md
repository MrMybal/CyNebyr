---
id: integration
title: Intégration du rendu et du moteur
description: Brancher Cyveyl et relier physique, audio, ECS, codecs d'assets et ordonnanceurs.
section: Référence
parent: overview
order: 70
sourceRevision: 4
---

## Moteur de rendu Cyveyl {#renderer}

Compiler avec `CYNEBYR_ENABLE_CYVEYL=ON` et lier `CyNebyr::CyveylExtension`.
Le paquet Cyveyl installé doit être en version 2.7 (2.7.0 ou un correctif 2.7
ultérieur) et fournit sa propre dépendance Cyprisme 0.8. Une extension compilée
contre un Cyveyl antérieur doit être recompilée, car 2.7.0 a modifié le stockage
du moteur de rendu et des scènes. Fournir un chemin `slangc`
au ShaderSystem de Cyveyl via `setSlangCompilerPath`, `CYVEYL_SLANGC` ou
`CYVEYL_SLANG_DIR`.

```cpp
cynebyr::VfxWorld world;
cynebyr::integration::CyveylVfxExtension vfx(world);
renderer.registerExtension(&vfx, 10);
// Chaque image : actualiser la caméra, simuler le monde, dessiner la scène hôte.
```

Appeler `vfx.prepare(system, instances)` pendant le chargement : les shaders sont
compilés et la mémoire réservée, l'effet démarre alors sans à-coup. Un effet qui ne
peut pas être créé est sauté, pas l'image : voir `stats().failedEffects` et `lastError()`.

Toutes les ressources GPU utilisent le périphérique fourni par Cyveyl ;
l'extension ne crée aucun second périphérique Vulkan. Elle inscrit son travail
dans le RenderGraph, importe ses tampons une fois par image et déclare les accès
des passes pour la synchronisation. Les shaders générés utilisent le modèle
bindless Cyveyl. Les étapes de sommets et de fragments utilisent `CYN_STORAGE_READONLY=1`.

| Étape hôte | Travail CyNebyr |
| --- | --- |
| `PreCullCompute` | Noyaux fluides, mise à jour et création des particules, événements GPU, export lumières et TLAS |
| `PreRayTrace` | Tampons de lumières et d'instances TLAS exportés disponibles pour l'hôte |
| `OpaqueLighting` | Particules mesh vers la cible HDR et la profondeur (modes raster et hybride) |
| `TransparentAndVolumetric` | Rubans, sprites et marche volumétrique vers la cible HDR, l'effet le plus lointain d'abord |

`BindSprite` et `BindRibbon` choisissent leur `blend` : `kBlendAdditive` pour les
étincelles et le feu, `kBlendAlpha` pour la fumée et la poussière, triées de l'arrière
vers l'avant sur la carte. Après l'enregistrement, le jeu donne ce que désignent les
numéros des modules :

```cpp
vfx.setMaterial(7, {smokeTexture, sampler}); // materialId de BindSprite, BindRibbon, BindMesh
cynebyr::integration::CyveylVfxMesh debris;
debris.positions = positions; // centimètres ; normals, uvs et indices sont facultatifs
debris.indices = indices;
const cynebyr::Status status = vfx.setMesh(5, debris); // meshId de BindMesh
```

La texture reste au jeu et a un alpha non multiplié ; les triangles sont copiés. Sans
matériau, un sprite est un disque doux, un ruban a des bords doux et un mesh la couleur
de sa particule. Les meshes sont éclairés par la première lumière directionnelle de la
scène.

Les événements des émetteurs Hybrid arrivent à `VfxWorldConfig::events` quelques images
plus tard, au plus `maxEventsPerStep` par pas, ceux des impacts les plus forts.

L'hôte doit relier les données de `lightBuffer()` et `tlasInstanceBuffer()` à sa liste
de lumières candidates et à sa construction du TLAS ; le traceur de chemins voit ainsi
les particules mesh. Les sprites ne sont pas éclairés par la scène, les particules mesh
n'ont ni ombre ni vecteurs de mouvement, et les images stéréo ne montrent aucun effet.
`DepthCollision` en production demande un accès échantillonné
à la profondeur et au Hi-Z de l'image précédente pendant la simulation. Les
matrices de caméra sont copiées par colonnes ; les axes droite/haut des sprites
proviennent des lignes 1 et 2 de la vue. Voir `examples/CyveylExtensionBootstrap.cpp`.

## Services du moteur {#services}

| Intégration | Interface publique | Responsabilité de l'hôte |
| --- | --- | --- |
| Physique / Cyphys | `IVfxPhysicsCollision` | Balayages par lots, sûrs en concurrence et sans allocation ; fournir contact, normale, fraction et matériau |
| Audio / CyPhonyr | `IVfxEventSink` | Consommer les événements bornés de collision, création et mort ; choisir le budget audio |
| ECS / CyOrbe | `VfxInstanceHandle`, `VfxWorld` | Créer/détruire les instances, synchroniser transformations et caméra, modifier les paramètres de jeu |
| Ordonnancement | `IJobSystem` | Fournir `parallelFor()` bloquant et un chemin courant sans allocation |
| Assets / CyKive | `IVfxAssetCodec` | Fournir un encodage de stockage si le format binaire par défaut ne convient pas |
| Outils / CyGameSDK | Réflexion des modules, validateur, `SlangCodegen` | Construire les graphes, afficher les diagnostics et recompiler après changement de topologie |

Les requêtes physiques contiennent des segments en espace de simulation et une
origine absolue en double précision. Ajouter l'origine pour retrouver les positions
mondiales. Les callbacks d'événements fournissent les positions de simulation et
mondiales absolues. Maintenir les services injectés en vie tant que le monde les
utilise. La [simulation](doc:simulation#events) précise les contrats de threads et
de retour des événements GPU.

## Backend GPU personnalisé {#custom}

Consommer `VfxWorld::gpuFrames()` et `gpuFluidFrames()` après chaque tick, ou appeler
une fois `queueGpuFrames(true)` puis `consumeGpuFrames(tick)` après les avoir exécutés,
quand images et ticks ne vont pas ensemble : chaque pas doit être exécuté une fois,
dans l'ordre. Allouer
les tampons selon les liaisons générées et les contrats partagés ; fournir les
données de caméra, compiler les points d'entrée et ordonnancer la chaîne indirecte
de mise à jour et de création. Gérer les dépendances GPU et les retours d'événements.
`VulkanRunner` et l'extension Cyveyl illustrent les deux modèles de liaison. Ils
n'intègrent pas automatiquement la profondeur, les matériaux ou l'éclairage d'un
autre moteur de rendu.
