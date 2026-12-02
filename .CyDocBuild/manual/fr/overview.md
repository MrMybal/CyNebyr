---
id: overview
title: CyNebyr
description: Créer des particules, de la fumée et du feu avec un graphe exécuté sur CPU, GPU ou en mode hybride.
section: Manuel
order: 0
sourceRevision: 2
---

## Pour commencer {#start}

CyNebyr 2.0.1 est la bibliothèque VFX C++20 de Cyngine. Les développeurs de moteurs
et d'outils construisent un `VfxSystem` contenant des émetteurs et, si nécessaire,
des grilles fluides. Le même graphe de modules typés peut être simulé sur CPU SIMD
ou compilé en shaders Slang spécialisés. L'application hôte fournit le rendu et
les intégrations physiques, audio ou ECS.

1. [Compiler et installer la bibliothèque](doc:installation).
2. [Créer un effet CPU](doc:quickstart).
3. [Choisir une cible d'exécution](doc:simulation).
4. [Intégrer un moteur de rendu ou un service du moteur](doc:integration).

## Choisir les composants {#components}

| Cible CMake | Fonction | Prérequis |
| --- | --- | --- |
| `CyNebyr::Core` | Graphes, compilateur, particules et fluides CPU, exécution, codec d'assets | C++20, CySokl 0.2+, CySkalyr 0.10+ |
| `CyNebyr::GpuShaders` | Bibliothèque Slang et chemins d'inclusion des shaders | Core |
| `CyNebyr::CyNebyr` | Core et GpuShaders réunis | Dépendances de Core |
| `CyNebyr::VulkanRunner` | Exécuteur GPU optionnel sans fenêtre | Vulkan 1.3, volk et Vulkan-Headers inclus |
| `CyNebyr::CyveylExtension` | Extension optionnelle pour le rendu Cyveyl | Cyveyl 2.0.1+ et ses dépendances |

La configuration CMake par défaut ne télécharge rien. `Core` ne dépend ni de Vulkan ni de
Cyveyl. Les cibles GPU et hybrides nécessitent un backend consommant les données
de chaque image ; appeler seulement `VfxWorld::tick()` ne soumet aucun travail GPU.

Le [suivi CyInsightLib](doc:tracing) optionnel mesure CyNebyr dans la session
partagée de l'application hôte, sans instrumenter les dépendances.

## Conventions et limites {#conventions}

Cyngine utilise +X vers l'avant, +Y vers la droite, +Z vers le haut, un repère main
gauche, des centimètres, des secondes et des radians. Les vecteurs et types
scalaires publics proviennent de CySkalyr et CySokl. Lire le chapitre
[repère et unités](doc:frame-units) avant d'importer un effet existant.

L'extension Cyveyl dessine les sprites et les volumes. Le dessin des rubans et
meshes, l'intégration des listes de lumières, du TLAS et des collisions de profondeur
en production demandent du travail côté moteur hôte ; le chapitre
[intégration](doc:integration#renderer) précise ces limites. Le
[dépannage](doc:troubleshooting) couvre les erreurs de configuration courantes.

## Licence {#license}

CyNebyr est sous licence MIT, copyright © 2026 MrMybal CyberAlien. Les conditions
du lecteur et des composants figurent dans les [licences](doc:licenses). Le lecteur
est généré avec CyDoc 0.2.0 ; Node.js sert uniquement à le générer, pas à le consulter.
