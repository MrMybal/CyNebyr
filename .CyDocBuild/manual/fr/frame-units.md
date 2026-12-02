---
id: frame-units
title: Repère, unités et migration des assets
description: Appliquer les coordonnées Cyngine, les centimètres, les radians et le format d'asset 2.
section: Référence
parent: overview
order: 60
sourceRevision: 1
---

## Contrat de coordonnées {#frame}

CyNebyr utilise +X vers l'avant, +Y vers la droite et +Z vers le haut dans un repère
main gauche. Une unité vaut un centimètre. Les temps sont en secondes et les angles
en radians, y compris `InitCone::halfAngle`. Les vecteurs sont ceux de CySkalyr ;
les matrices utilisent des vecteurs colonnes, un stockage par colonnes et
`clip = M * v`. Aucune conversion n'est nécessaire aux frontières des autres
bibliothèques Cyngine respectant ces conventions.

| Grandeur | Unité ou convention |
| --- | --- |
| Position, rayon, taille, cellule de grille, distance de LOD | cm |
| Vitesse | cm/s |
| Accélération | cm/s² ; gravité par défaut `(0, 0, -981)` |
| Angles, vitesse angulaire | rad, rad/s |
| Fréquence et extinction par longueur | cm⁻¹ |
| Température, couleurs, rapports, concentrations de combustible et densité | Conserver les valeurs propres au modèle |

`cyskalyr::DVec3` stocke les positions absolues des grands mondes. Les particules
restent en simple précision relativement à leur instance ou à l'origine flottante.
Voir la [simulation](doc:simulation#lwc) pour le recentrage de l'origine.

## Convertir une ancienne scène {#migration}

CyNebyr 1.x utilisait +X vers la droite, +Y vers le haut et −Z vers l'avant, en mètres.
Convertir ses positions, déplacements, vitesses et accélérations ainsi :

```text
new (x, y, z) = (-old z, old x, old y) * 100
```

Les directions changent de repère sans mise à l'échelle. Les inverses de longueurs,
tels que la fréquence du bruit, sont multipliés par 0,01. Les temps, rapports et
intensités photométriques conservent leurs valeurs. Convertir les angles de cône
en degrés vers les radians et renommer `angleDegrees` en `halfAngle`. Changer le
signe de la force du vortex pour préserver l'ancien sens physique de rotation.
Le changement de main impose aussi de vérifier produits vectoriels et ordre des
sommets ; les faces avant Cyngine sont orientées dans le sens horaire.

Pour une grille fluide 2D, utiliser `dimX == 1` dans Y-Z au lieu de l'ancien
`dimZ == 1`. Ne pas réinterpréter silencieusement les assets binaires : le format 1
est refusé avec `VersionMismatch`. Réexporter la scène avec le repère actuel et
le format 2.

## Matrices GPU partagées {#matrices}

`GpuFrameConstants::viewProj`, `GpuRenderConstants::viewProj` et `prevViewProj`,
ainsi que `GpuVolumeRenderDesc::invViewProj`, contiennent quatre colonnes float4,
comme `cyskalyr::Mat4`. Les shaders les appliquent par `cynTransformColumns`.
`GpuTlasInstance::transform` conserve le rangement Vulkan 3×4 par lignes.
