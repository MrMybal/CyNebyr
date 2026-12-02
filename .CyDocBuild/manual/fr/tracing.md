---
id: tracing
title: Débogage avec CyInsightLib
description: Capturer les temps et compteurs CyNebyr dans la session commune de l'application.
section: Référence
parent: integration
order: 75
sourceRevision: 1
---

## Activer l'instrumentation {#build}

Configurer avec `-DCYNEBYR_TRACE=ON`. La valeur par défaut est OFF et ne nécessite
ni les en-têtes CyInsightLib ni son runtime. Seules les implémentations de CyNebyr
et les exécutables de ce dépôt sont instrumentés ; les dépendances ne sont ni
modifiées ni recompilées avec le suivi. Les en-têtes publics et le rangement des
objets CyNebyr restent identiques.

```sh
cmake -S . -B build/trace -DCYNEBYR_TRACE=ON -DCYNEBYR_BUILD_TESTS=ON -DCYNEBYR_BUILD_EXAMPLES=ON
cmake --build build/trace --config Release
ctest --test-dir build/trace -C Release --output-on-failure
```

Le suivi est indépendant de l'optimisation. Il fonctionne en Release, Debug et
RelWithDebInfo avec des dépendances binaires compatibles. Les prérequis habituels
des paquets CySokl/CySkalyr restent nécessaires.

La compilation réutilise d'abord `CyInsightLib::CyInsightLib` fournie par l'hôte,
puis cherche un paquet installé CyInsightLib 0.1.0+. À défaut, elle récupère la
révision fixée par le guide, `fc67532b4e4d4a848820e537b594ccb003ef3895`, depuis le
[dépôt privé CyInsightLib](https://github.com/MrMybal/CyInsightLib). Utiliser le
gestionnaire d'identifiants Git habituel. Seul ce recours explicitement activé
nécessite le réseau. Hors ligne, définir `FETCHCONTENT_SOURCE_DIR_CYINSIGHTLIB`, ou
fournir le paquet installé par `CMAKE_PREFIX_PATH` / `CyInsightLib_DIR`.

## Capturer un exemple ou un test {#capture}

Les exécutables fournis démarrent une session uniquement si `CYNEBYR_TRACE_FILE`
n'est pas vide. Exemple PowerShell après la compilation ci-dessus :

```powershell
$env:CYNEBYR_TRACE_FILE = "$PWD/build/trace/sparks.cytrace"
./build/trace/Release/cynebyr_cpu_sparks_and_physics_audio.exe
Remove-Item Env:CYNEBYR_TRACE_FILE
```

Choisir un dossier parent existant et un fichier distinct pour chaque processus
concurrent. Un échec de démarrage est signalé sur stderr sans interrompre le travail
de l'application. Les captures contiennent des emplacements source et peuvent
inclure des journaux applicatifs ; les fichiers `.cytrace` sont exclus de Git.

Le test dédié `cynebyr_trace_integration` possède explicitement sa session et écrit
`cynebyr-integration.cytrace` dans son dossier de travail de compilation. Les autres
exécutables de test utilisent l'aide pilotée par variable d'environnement. Ne pas
attribuer le même chemin de sortie à des processus CTest parallèles.

## Intégrer une application hôte {#host}

CyNebyr ne crée jamais de session et n'ouvre aucun fichier de capture depuis son
code de bibliothèque. L'application possède `cyi::Session`, appelle `Start()`,
délimite les images avec `CYI_FRAME_BEGIN` / `CYI_FRAME_END` et peut appeler `Read()`
pour un affichage en direct. Un `cyi::Config::file` vide conserve uniquement le
direct. `Read()` peut allouer ; le garder hors simulation et enregistrement du
rendu. Avec `background_thread=false`, appeler `Pump()` depuis le code de contrôle.

Fournir le runtime **partagé** commun avant d'ajouter CyNebyr comme sous-répertoire,
et lier l'hôte au même runtime. CyNebyr exige cette forme pour que les exécutables,
DLL et plugins alimentent une seule session. Aligner compilateur, ABI, architecture
et paramètres CRT/STL. Rejoindre les producteurs et fermer les portées avant
d'arrêter la session ou de décharger des modules. Ne jamais gérer de session dans
`DllMain`.

Un paquet CyNebyr instrumenté annonce `CyNebyr_HAS_TRACE=ON` et appelle
`find_dependency(CyInsightLib 0.1.0 CONFIG)`. Fournir aux consommateurs un paquet
CyInsightLib partagé compatible, installé séparément. CyNebyr n'installe pas de
copie privée du runtime récupéré. Sous Windows, déployer son unique DLL avec
l'application ; les exécutables fournis la copient automatiquement. Les autres
plateformes doivent résoudre le même runtime partagé par la configuration du
chargeur de l'application.

## Mesures disponibles {#measurements}

Les portées utilisent le préfixe `CyNebyr.` : ticks et émetteurs du monde,
particules CPU et travail des workers, fluides, rubans, validation du graphe,
rangement des paramètres, génération et compilation Slang, encodage/décodage
d'assets, retour d'événements, opérations Vulkan et enregistrement de l'extension
Cyveyl. Les calculs par particule et par cellule ne sont pas suivis individuellement.

Les compteurs du monde donnent les particules CPU vivantes, instances, émetteurs
éliminés, événements transmis et données d'émetteurs GPU. `Particles.LastStep.*`
décrit le dernier émetteur CPU traité, pas une somme de tous les émetteurs. Les
journaux d'échec du graphe et de Slang renvoient aux diagnostics déjà retournés.

Les portées liées au GPU mesurent l'enregistrement CPU, les transferts et les
attentes de soumission ; elles n'annoncent pas de temps d'exécution GPU calibrés.
Pour retirer l'instrumentation d'un binaire, recompiler CyNebyr avec
`CYNEBYR_TRACE=OFF`.
