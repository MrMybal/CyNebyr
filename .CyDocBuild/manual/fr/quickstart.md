---
id: quickstart
title: Créer un effet CPU
description: Construire un émetteur, simuler soixante images et consulter le nombre de particules vivantes.
section: Manuel
parent: overview
order: 20
sourceRevision: 1
---

## Objectif {#goal}

Créer un effet CPU déterministe sans moteur de rendu. Commencer par
[installer le paquet et lier l'exécutable](doc:installation#consume).
Le programme ci-dessous émet des étincelles pendant une seconde simulée et affiche
le nombre de particules vivantes. Il ne dessine pas d'image ; un moteur hôte doit
consommer les données des particules pour les afficher.

## Exemple complet {#example}

```cpp
#include <cynebyr/CyNebyr.h>
#include <cstdio>

int main() {
    cynebyr::VfxSystem effect("Sparks");
    cynebyr::VfxEmitter emitter;
    emitter.name = "Sparks";
    emitter.target = cynebyr::SimTarget::Cpu;
    emitter.capacity = 2048;
    emitter.add(cynebyr::SpawnRate{500.0f})
           .add(cynebyr::InitCone{})
           .add(cynebyr::InitLifetime{})
           .add(cynebyr::Gravity{});
    effect.addEmitter(emitter);

    cynebyr::VfxWorld world;
    const auto instance = world.spawn(effect, {0.0, 0.0, 0.0});
    if (!instance.valid()) return 1;
    world.setCamera({{0.0, -500.0, 170.0}, {}});
    for (int frame = 0; frame < 60; ++frame)
        world.tick(1.0f / 60.0f);
    std::printf("Alive: %u\n", static_cast<unsigned>(world.stats().cpuAlive));
    return world.stats().cpuAlive > 0 ? 0 : 1;
}
```

## Comprendre le résultat {#result}

`SpawnRate` définit le nombre de particules par seconde, `InitCone` initialise leur
direction et leur vitesse, `InitLifetime` fixe leur durée de vie et `Gravity` les
accélère vers -Z. La bibliothèque utilise des centimètres : la caméra est placée
à 500 cm sur le côté et 170 cm de hauteur. Le frustum par défaut désactive
l'élimination par frustum. L'émetteur utilise l'espace local par défaut.

`world.spawn()` copie le système et alloue son état d'exécution. Conserver le handle
de l'instance pour déplacer ou détruire l'effet. Appeler `setCamera()` avant `tick()`
à chaque image lorsque la caméra bouge. Lire `world.stats()` ou
`world.cpuSimulator(instance, 0)` pour examiner le résultat. Ajouter un module de
rendu et un chemin de rendu hôte pour obtenir une image visible.

## Modifier l'effet {#next}

Choisir un `emitter.seed` fixe pour reproduire une scène. Ajouter les modules avant
d'insérer l'émetteur dans le système. Les modifications du graphe doivent être
[validées](doc:graph#validation). Exposer les paramètres de jeu avec
`VfxSystem::exposeParam()` et `bindParam()`, puis modifier les valeurs de l'instance
avec `VfxWorld::setParam()`.

Pour des exemples complets côté hôte, consulter
`examples/CpuSparksAndPhysicsAudio.cpp`, `examples/FluidSmokeAndFireSim.cpp` et
`examples/CyveylExtensionBootstrap.cpp` dans les sources. Poursuivre avec la
[simulation](doc:simulation) ou le [graphe et la génération de shaders](doc:graph).
