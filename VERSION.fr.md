# Historique des versions de CyNebyr

[English](VERSION.md)

## Prochaine version

- Instrumentation optionnelle `CYNEBYR_TRACE` par le runtime partagé commun CyInsightLib de
  l'application : portées monde/CPU/fluides/compilateur/assets/enregistrement GPU, compteurs
  et journaux d'échec.
- Les exemples et exécutables de test peuvent capturer vers `CYNEBYR_TRACE_FILE` ; les bibliothèques
  ne possèdent ni session ni fichier. Le mode OFF ne dépend pas de CyInsightLib. Les dépendances
  ne sont pas instrumentées.
- Guide de suivi anglais/français dans le manuel CyDoc 0.2.0.

## Distribution et limites d'intégration

CyNebyr est distribué sous forme de bibliothèque source. Son numéro de version
n'établit pas de désignation Alpha/Beta/Stable distincte. La liste actuelle des
problèmes est tenue dans le [suivi du projet](https://github.com/MrMybal/CyNebyr/issues) ;
ces notes ne constituent pas un inventaire de chaque bug.

- L'extension Cyveyl dessine les sprites et volumes. Les rubans et meshes, la consommation
  des listes de lumières et données TLAS exportées, et l'accès à la profondeur/Hi-Z de l'image
  précédente demandent une intégration côté hôte.
- Les émetteurs GPU et hybrides nécessitent un backend GPU ; `VfxWorld::tick()` seul ne soumet
  aucun travail au GPU.
- Le format `.cynebyr` 1 est refusé ; réexporter les anciennes scènes au format 2, en centimètres
  et avec +Z vers le haut.
- Le manuel bilingue local utilise CyDoc 0.2.0 ; il s'agit de la version du lecteur et de
  l'outillage, pas de celle de CyNebyr.
- Les dépendances natives doivent correspondre à l'architecture cible et au même choix
  de bibliothèques statiques ou partagées.

## 2.0.1 — Cyveyl 2.0.1

- L'extension Cyveyl nécessite Cyveyl 2.0.1 (`find_package` /
  `find_dependency(Cyveyl 2.0.1)`) : le stockage de `GpuScene` et `RtScene` a changé ; une
  extension construite contre 2.0.0 doit être recompilée.
- Aucun autre changement : mêmes API et résultats ; seule la version inscrite en tête des
  sources Slang générées change.

## 2.0.0 — CyNebyr sur CySokl / CySkalyr, dans le repère et les unités Cyngine

- **Dépendances :** CySokl 0.2 et CySkalyr 0.10, installés en paquets statiques ou partagés
  cohérents. L'extension Cyveyl nécessite Cyveyl 2.0.1 (Cyprisme 0.5) : 2.0.1 a modifié
  `GpuScene` et `RtScene`, imposant de recompiler une extension construite contre 2.0.0.
- **Types :** l'API publique emploie explicitement les types CySokl et CySkalyr :
  `cysokl::u32`, `cysokl::f32`, `cyskalyr::Vec3`, `cyskalyr::Vec4`, `cyskalyr::DVec3`
  pour les grandes coordonnées, `cyskalyr::Aabb`, `cyskalyr::Plane`, `cyskalyr::Frustum`.
  Les anciens `Vec2/3/4`, `WorldPos`, `Aabb`, `Plane`, `Frustum`, utilitaires scalaires et
  copies C++ de PCG32 / FNV-1a ont été retirés. `cyskalyr::pcgHash`, `cyskalyr::unitFloat`,
  `cysokl::fnv1a64` et `cysokl::Pcg32` donnent les mêmes bits.
- **Repère et unités :** +X vers l'avant, +Y vers la droite, +Z vers le haut, main gauche,
  1 unité = 1 cm et radians ([table détaillée](docs/FrameAndUnits.md)), dans les valeurs
  par défaut, shaders et tests. `InitCone::angleDegrees` devient `InitCone::halfAngle`
  en radians. Une grille fluide 2D utilise `dimX == 1` dans Y-Z. Le vortex suit le sens de
  rotation Cyngine. `VfxCamera::frustum` n'a plus de drapeau `enabled` : le frustum par
  défaut contient tout.
- **Déterminisme :** les fonctions élémentaires proviennent de CySkalyr ; MSVC, GCC,
  Clang et Android ARM64 donnent les mêmes bits sur les observables de
  `cynebyr_fingerprints` et `tests/data/fingerprints.txt`.
- **Formats :** `.cynebyr` version 2 ; les fichiers version 1 sont refusés avec un message.
  Les matrices des structures GPU partagées sont stockées par colonnes.
- **Tests :** `cynebyr_dependency_link`, `cynebyr_frame_unit_invariance` (trajectoires
  1.x converties), `cynebyr_fingerprints` et `scripts/build_android.py --shared --run-tests`.
- **Corrections :** GCC compile les tests ; le cache SPIR-V des tests GPU suit la
  bibliothèque de shaders.

## 1.0.0 — Première version complète, jalons 0 à 5

- **Jalon 0 :** paquet CMake (`find_package(CyNebyr CONFIG)`), types de base C++20,
  générateur PCG32 sans état, détection CPU à l'exécution, ordonnanceur, allocateur par
  image, contrats GPU C++/Slang, graphe typé avec réflexion statique, chronologie d'émission,
  paramètres de jeu et format binaire `.cynebyr` autonome (`IVfxAssetCodec`).
- **Jalon 1 :** simulation CPU SIMD (scalar / SSE2 / AVX2 / AVX-512 / NEON / SVE,
  résultats identiques, sélection à l'exécution), aucune allocation par étape,
  déterminisme entre nombres de threads, événements (`IVfxEventSink`), collisions
  physiques (`IVfxPhysicsCollision`), rubans CPU, `VfxWorld` avec grandes coordonnées,
  origine flottante, LOD, élimination et budgets, anneau GPU vers CPU borné.
- **Jalon 2 :** `GraphValidator` (SoA minimal, code mort, cycles, règles GPU), `SlangCodegen`
  (shader spécialisé par émetteur, paramètres modifiables sans recompilation, hachage de
  topologie), bibliothèque `CyNebyr::GpuShaders` et compilation SPIR-V des points d'entrée.
- **Jalon 3 :** fumée et feu eulériens 2D/3D (référence CPU et `FluidGrid2D3D.slang`) :
  MacCormack, confinement de vorticité, projection Jacobi cohérente à stencil large,
  combustion, émission de corps noir, couplage vers les particules et marche volumétrique.
- **Jalon 4 :** `CyNebyr::VulkanRunner` (Vulkan 1.3 sans fenêtre, volk inclus), parité CPU/GPU,
  événements GPU vers GPU, retour GPU vers CPU, parité fluide et validation Vulkan avec
  contrôle de synchronisation.
- **Jalon 5 :** `CyNebyr::CyveylExtension` (liaisons bindless, passes RenderGraph, sprites,
  volumes, exports lumières/TLAS), mesures, scripts, exemples et guide des consommateurs.
