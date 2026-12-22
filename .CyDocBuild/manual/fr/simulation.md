---
id: simulation
title: Simulation CPU, GPU et hybride
description: Choisir l'exécution, gérer les origines flottantes et transmettre des événements bornés.
section: Référence
parent: overview
order: 40
sourceRevision: 3
---

## Choisir la cible {#targets}

`SimTarget::Cpu` simule les particules dans `VfxWorld` avec `CpuParticleSim`.
`SimTarget::Gpu` et `SimTarget::Hybrid` utilisent des chronologies CPU, les grandes
coordonnées, les LOD et les budgets, puis produisent des données d'image GPU.
Un backend GPU exécute leur simulation. Les effets hybrides peuvent renvoyer des
événements GPU bornés et asynchrones vers les services CPU.

Le simulateur CPU utilise des tableaux SoA alignés, une sélection SIMD à l'exécution
et un `IJobSystem` injectable. Il alloue son stockage pendant l'initialisation ;
`step()` et `VfxWorld::tick()` évitent les allocations sur le tas. Les valeurs
aléatoires dépendent de la graine, de l'identifiant de particule, du tick et du flux,
de sorte que l'ordonnancement ne les modifie pas.

## Ordre d'une image {#frame}

1. Décaler les particules en espace monde si l'origine de l'effet a changé ; tourner
   et agrandir les particules locales si l'effet l'a été.
2. Avancer l'âge, appliquer les modules de mise à jour, intégrer la vitesse,
   résoudre les collisions et déterminer les morts.
3. Émettre les événements de collision et de mort bornés et compacter les particules
   vivantes.
4. Créer les particules de la chronologie et des événements, appliquer leurs modules
   d'initialisation et émettre les événements de création.

Les deux chemins limitent les créations à la capacité libre et reçoivent leurs
identifiants de la même chronologie CPU. Employer un pas de temps fixe et les
mêmes valeurs de graphe pour comparer des exécutions. Les niveaux SIMD CPU
préservent l'ordre des opérations scalaires ; la parité flottante GPU utilise des
tolérances et ne constitue pas une garantie universelle d'identité binaire.

## Sélectionner le SIMD {#simd}

Les implémentations sont scalar, SSE2, AVX2, AVX-512, NEON et SVE, selon l'architecture
et le compilateur. La sélection automatique respecte le backend actif de CySokl et
`CYSOKL_MAX_CPU_BACKEND`. `CYNEBYR_SIMD` peut imposer un niveau disponible ;
`scripts/verify_simd.py` exerce les niveaux pris en charge. Éviter les options
globales de calcul flottant rapide et d'architecture native pour une application
portable et déterministe.

## Placer les effets dans un grand monde {#lwc}

Les instances et la caméra utilisent `cyskalyr::DVec3`, en centimètres. Les particules
locales restent relatives à leur instance. Les particules en espace monde restent
relatives à une origine flottante en double précision, propre à chaque instance et qui
la suit : elle se déplace quand l'effet s'en éloigne de plus de
`VfxWorldConfig::rebaseDistance` (204800 cm par défaut) ; `rebaseSnap` vaut 6400 cm par
défaut. La lire avec `simulationOrigin()`. `VfxWorldConfig::originPerInstance = false`
donne une seule origine pour tous, déplacée par `setCamera()`. Les lieux donnés aux
modules d'un émetteur en espace monde sont des positions dans le monde. Fournir la
caméra avant chaque tick, pour le LOD et l'élimination.

Les émetteurs disposent de quatre niveaux de LOD, de multiplicateurs de taux
d'émission, de limites de distance pour les collisions et fluides, et d'une
élimination par distance ou frustum. Choisir `Pause`, `TickLowRate` ou `Kill` selon
l'effet. Les budgets globaux de particules CPU et GPU se trouvent dans
`VfxWorldConfig`. Si un effet disparaît, examiner `emitterInfo()` et les budgets.

## Événements et threads {#events}

Injecter `IVfxEventSink` par `VfxWorldConfig::events`. `VfxEvent` contient le type,
les identifiants d'émetteur et de particule, le tick, la position de simulation,
la position mondiale absolue, la vitesse, les informations d'impact et les
identifiants d'instance et de système. Les modules d'événements limitent leur
production par image. `SpawnFromEvents` relie les enfants à un émetteur source ;
la transmission GPU vers GPU évite un retour CPU.

L'extension Cyveyl relit les événements des émetteurs Hybrid et les confie à
`VfxWorld::postEvents()` : le `tick()` suivant les livre, avec quelques images de retard.
Dans un autre backend, faire de même ou configurer `EventReadbackRing`, soumettre les
copies achevées du backend, puis vider l'anneau vers le récepteur. Avec N emplacements,
la livraison arrive N−1 images plus tard ; le budget retient les impacts les plus
forts. L'hôte gère les copies GPU et la synchronisation.

Piloter chaque monde ou simulateur depuis un seul thread. Les callbacks du
récepteur s'exécutent sur le thread appelant, une fois tous les effets avancés ; ils
peuvent créer, détruire ou déplacer des effets. Avec `VfxWorldConfig::jobs`, les
effets avancent en parallèle. Les balayages physiques peuvent
s'exécuter sur des workers et doivent traiter sans allocation des plages disjointes
en toute sûreté. Le `parallelFor()` d'un ordonnanceur injecté doit attendre la fin
du travail. Voir l'[intégration](doc:integration#services).
