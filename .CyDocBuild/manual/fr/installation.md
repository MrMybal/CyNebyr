---
id: installation
title: Compilation et installation
description: Configurer CMake, sélectionner les backends optionnels et utiliser le paquet installé.
section: Manuel
parent: overview
order: 10
sourceRevision: 2
---

## Prérequis {#requirements}

Utiliser CMake 3.24 ou ultérieur et un compilateur C++20 tel que MSVC 2022, GCC ou
Clang. Installer d'abord CySokl 0.2 ou ultérieur et CySkalyr 0.10 ou ultérieur.
Ces deux dépendances doivent être toutes deux statiques ou toutes deux partagées.
CyNebyrCore est lui-même une bibliothèque statique. Employer des dépendances natives
avec un compilateur, une architecture et une configuration de compilation compatibles.

Cloner `https://github.com/MrMybal/CyNebyr.git`. Renseigner `CMAKE_PREFIX_PATH` avec
les préfixes d'installation des dépendances, ou définir `CySokl_DIR` et
`CySkalyr_DIR` vers les dossiers contenant leurs configurations de paquet.
Sans indication explicite, la compilation essaie les préfixes `build/install`
des dépôts voisins, ou `build/install-linux` sous Linux. La compilation CMake par
défaut ne télécharge aucune dépendance. Le [suivi CyInsightLib](doc:tracing)
optionnel peut récupérer son runtime figé lorsqu'il est explicitement activé.

## Windows {#windows}

Depuis la racine du dépôt, après installation des dépendances :

```sh
cmake --preset windows-x64-tests
cmake --build --preset windows-x64-tests
ctest --preset windows-x64-tests
cmake --install build/windows-x64-tests --config Release --prefix build/install
```

Ces commandes compilent la bibliothèque CPU, les exemples et les programmes de
régression. Les contrôles de compilation Slang nécessitent aussi `slangc` ; définir
`CYNEBYR_SLANG_DIR`, `SLANG_DIR` ou `VULKAN_SDK` vers son installation. Une application
utilisant uniquement le CPU n'a pas besoin de pilote Vulkan.

## Compilations portables et Android {#portable}

Avec Ninja et un compilateur C++ configuré :

```sh
cmake --preset portable-tests -DCMAKE_BUILD_TYPE=Release
cmake --build --preset portable-tests
ctest --preset portable-tests
cmake --install build/portable-tests --prefix build/install
```

Pour Android ARM64, installer le NDK Android et les versions Android correspondantes
de CySokl et CySkalyr. `python scripts/build_android.py --help` décrit les chemins
explicites des dépendances et les options du NDK. Le script utilise l'API 28 par
défaut. `--shared` sélectionne les préfixes des dépendances partagées ; `--run-tests`
exécute les suites sur un appareil connecté par ADB. Le preset CMake distinct
`android-arm64` cible l'API 29.

## Composants optionnels {#options}

| Option | Défaut | Effet |
| --- | --- | --- |
| `CYNEBYR_BUILD_TESTS` | OFF | Suites CPU, graphe, fluides et contrats |
| `CYNEBYR_BUILD_GPU_TESTS` | OFF | Exécuteur Vulkan sans fenêtre et suite de parité GPU |
| `CYNEBYR_BUILD_MEASUREMENTS` | OFF | Exécutable de mesure |
| `CYNEBYR_BUILD_EXAMPLES` | OFF | Programmes d'exemple |
| `CYNEBYR_ENABLE_CYVEYL` | OFF | Extension Cyveyl nécessitant Cyveyl 2.0.1+ |
| `CYNEBYR_SANITIZE_ADDRESS` | OFF | AddressSanitizer ; également UBSan avec les compilateurs compatibles hors MSVC |

Le preset `windows-x64-gpu` ajoute les tests GPU et les mesures. Définir
`CYNEBYR_VK_LAYER_PATH` vers le dossier des couches de validation et
`CYNEBYR_REQUIRE_VALIDATION_LAYERS=ON` pour les rendre obligatoires.
L'exécution GPU nécessite Vulkan 1.3.

## Utiliser le paquet {#consume}

Ajouter le préfixe d'installation CyNebyr et ceux des deux dépendances au
`CMAKE_PREFIX_PATH` du projet consommateur, puis utiliser :

```cmake
find_package(CyNebyr 2.0.1 CONFIG REQUIRED)
target_link_libraries(game PRIVATE CyNebyr::CyNebyr)
```

`CyNebyr::CyNebyr` réunit `Core` et `GpuShaders`. `CyNebyr_SHADERS_DIR` désigne
`share/CyNebyr/shaders` ; `CyNebyr_SLANG_INCLUDE_DIRS` contient les racines des
shaders et des en-têtes partagés pour `slangc` ou libslang. Installer les dossiers
complets des en-têtes, bibliothèques, shaders et du paquet CMake.
[Créer un premier effet](doc:quickstart).
