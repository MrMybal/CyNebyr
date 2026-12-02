---
id: troubleshooting
title: Dépannage
description: Résoudre les paquets absents, effets invisibles, erreurs de shader et assets incompatibles.
section: Manuel
parent: overview
order: 90
sourceRevision: 1
---

## CMake ne trouve pas les dépendances {#packages}

Vérifier que CySokl et CySkalyr sont installés pour la plateforme cible. Ajouter
leurs deux préfixes à `CMAKE_PREFIX_PATH`, ou fournir leurs dossiers de paquet
`*_DIR`. Vérifier les versions minimales 0.2 et 0.10 respectivement et employer
deux dépendances statiques ou deux partagées. Relancer la configuration après
correction ; CMake doit afficher les versions et types sélectionnés.

Si l'extension Cyveyl est activée, fournir également Cyveyl 2.0.1+ et ses dépendances.
Une application utilisant seulement Core peut laisser l'extension désactivée.

## La simulation fonctionne mais rien n'apparaît {#invisible}

Consulter `world.stats()` et `world.emitterInfo()`. Un compteur nul peut venir des
paramètres d'émission, de la capacité, de la durée de vie, de l'élimination ou des
budgets de particules. Placer une caméra proche, en centimètres, et examiner les
diagnostics du graphe. Vérifier que le pas de temps est positif et que l'émetteur
n'a pas dépassé sa durée sans boucle.

Un compteur CPU positif confirme la simulation, pas le rendu. Ajouter les modules
de rendu et consommer les données dans un moteur hôte. Pour les émetteurs GPU et
hybrides, exécuter les données d'image GPU avec le backend après le tick du monde.
Vérifier les ressources et l'ordre des passes dans l'[intégration](doc:integration).

## La configuration Slang ou Vulkan échoue {#gpu}

Définir une installation réelle du compilateur par `CYNEBYR_SLANG_DIR`, `SLANG_DIR`
ou `VULKAN_SDK`. Fournir les dossiers installés des shaders et en-têtes partagés
à la compilation des shaders. Vérifier que le modèle de liaison correspond au backend.

Pour les tests GPU, utiliser un pilote compatible Vulkan 1.3. Si les couches de
validation sont obligatoires, faire pointer `CYNEBYR_VK_LAYER_PATH` vers le dossier
contenant `VkLayer_khronos_validation.json`. Le ShaderSystem Cyveyl nécessite son
propre chemin de compilateur. Corriger le premier diagnostic de compilation ou
Vulkan avant de réessayer.

## L'échelle ou l'orientation de l'effet est incorrecte {#units}

Utiliser des centimètres et +Z vers le haut. Fournir les angles en radians. Une
scène source en mètres nécessite de convertir longueurs, vitesses, accélérations
et inverses de longueurs ; renommer un axe ne suffit pas. Consulter le chapitre
[repère et unités](doc:frame-units#migration).

## Un ancien asset ne se charge pas {#assets}

Le refus `VersionMismatch` du format 1 est volontaire. Réexporter la scène avec
le repère actuel, ses unités et le format binaire 2. Si le contrôle d'intégrité
échoue, vérifier les octets du fichier et le backend d'encodage. Ne pas modifier
le numéro de version dans le binaire ni ignorer un statut d'échec.

## Les événements arrivent en retard {#events}

Les événements GPU vers CPU utilisent un anneau borné avec N−1 images de latence.
Vérifier les copies et leur achèvement côté backend, la vidange de l'anneau et
les budgets par type. Au-delà du budget, les impacts faibles peuvent être omis.
Les callbacks CPU s'exécutent sur le thread appelant ; les balayages physiques
peuvent s'exécuter sur des workers. Voir les [événements et threads](doc:simulation#events).

Pour un problème non résolu, fournir un graphe minimal, les versions des dépendances,
la plateforme, la cible choisie et le diagnostic utile dans le
[suivi des problèmes du projet](https://github.com/MrMybal/CyNebyr/issues).
