---
id: fluids
title: Fumée, feu et grilles fluides
description: Configurer les fluides 2D et 3D, coupler les particules et dessiner des volumes.
section: Référence
parent: simulation
order: 50
sourceRevision: 1
---

## Configurer une grille {#grid}

Ajouter un `FluidGridDesc` au système avec `VfxSystem::addFluid()`. Lui donner un
nom unique que `SampleFluidVelocity` et `BindVolume` pourront référencer. Définir
les dimensions, la taille des cellules, l'origine, la cible de simulation et les
sources. Les longueurs sont en centimètres. Une grille 2D utilise `dimX == 1` et
occupe le plan vertical Y-Z ; les autres grilles sont en 3D.

Les champs sont des tableaux float4 centrés sur les cellules : vitesse, grandeurs
scalaires (densité, température au-dessus de l'ambiante, combustible et divergence),
pression et données auxiliaires de rotationnel. La poussée agit à l'opposé de
`gravityDir`, donc vers +Z par défaut. `examples/FluidSmokeAndFireSim.cpp` fournit
un exemple CPU complet.

## Ordre du solveur {#solver}

Le solveur CPU et `FluidGrid2D3D.slang` utilisent la même succession :

1. Injecter densité, combustible, température et vitesse à partir des sources.
2. Transporter la vitesse et les scalaires avec un échantillonnage trilinéaire
   borné et une correction MacCormack optionnelle avec limiteur.
3. Brûler le combustible, libérer chaleur et fumée, appliquer expansion, poussée
   et dissipation, puis limiter la vitesse selon la contrainte CFL.
4. Calculer le rotationnel et appliquer le confinement de vorticité.
5. Calculer la divergence, résoudre la pression par itérations Jacobi paires et
   impaires, projeter la vitesse et imposer les parois solides.

L'opérateur de pression de la grille colocalisée utilise le Laplacien large
cohérent avec la divergence et le gradient centrés. Initialiser les tampons avant
la simulation. Les étapes CPU n'allouent pas et sont déterministes quel que soit
le nombre de workers.

## Coupler particules et volumes {#coupling}

`SampleFluidVelocity` rapproche la vitesse d'une particule de celle du fluide
échantillonné. `VfxWorld` lie automatiquement les champs fluides CPU via
`IVfxVelocityField` ; le shader GPU échantillonne `gFluidVelocity`. Faire correspondre
le nom référencé et l'espace de simulation à la grille. Le coefficient de couplage
est borné au travers de son facteur de pas de temps.

`VolumeRaymarch.slang` intègre la densité avec l'extinction Beer–Lambert, une lumière
directionnelle, une courte marche d'ombre, un éclairage ambiant et l'émission de
feu de corps noir. La profondeur reversed-Z de la scène limite l'occlusion par
les objets opaques. L'hôte doit fournir les ressources de profondeur et HDR et
ordonnancer la passe. Côté CPU, `blackbodyRGB()` et `fireEmission()` fournissent
les fonctions correspondantes de couleur et d'émission.

## Maîtriser le coût {#cost}

Le coût augmente avec le nombre de cellules et les itérations de pression.
Commencer avec une petite grille, augmenter sa résolution selon le besoin visuel
et utiliser les LOD de l'émetteur et du monde pour les effets lointains. Une grille
2D peut représenter de la fumée verticale pour un coût bien inférieur à un volume
3D. Voir les limites de rendu dans l'[intégration Cyveyl](doc:integration#renderer).
