# Historique des versions de CyNebyr

[English](VERSION.md)

## Distribution et limites d'intégration

CyNebyr est distribué sous forme de bibliothèque source. Son numéro de version
n'établit pas de désignation Alpha/Beta/Stable distincte. La liste actuelle des
problèmes est tenue dans le [suivi du projet](https://github.com/MrMybal/CyNebyr/issues) ;
ces notes ne constituent pas un inventaire de chaque bug.

- L'extension Cyveyl dessine les sprites, les rubans, les meshes et les volumes. La consommation
  des listes de lumières et données TLAS exportées, et l'accès à la profondeur/Hi-Z de l'image
  précédente demandent une intégration côté hôte. Les sprites ne sont pas éclairés, les particules
  mesh n'ont ni ombre ni vecteurs de mouvement, et les images stéréo ne montrent aucun effet.
- Les émetteurs GPU et hybrides nécessitent un backend GPU ; `VfxWorld::tick()` seul ne soumet
  aucun travail au GPU.
- Le format `.cynebyr` 1 est refusé ; réexporter les anciennes scènes au format 2, en centimètres
  et avec +Z vers le haut.
- Le manuel bilingue local utilise CyDoc 0.2.0 ; il s'agit de la version du lecteur et de
  l'outillage, pas de celle de CyNebyr.
- Les dépendances natives doivent correspondre à l'architecture cible et au même choix
  de bibliothèques statiques ou partagées.

## À paraître

- **Limites de taille (B1)** : `VfxLimits` fixe les plus grands nombres de particules, d'événements
  par image, de cellules de fluide, d'itérations de fluide, de cellules de champ de vecteurs, de
  segments de ruban et de lumières d'un effet. `loadVfxSystem(path, out, codec, limits)` refuse un
  fichier qui les dépasse ; `VfxWorldConfig::limits` et `SlangCodegenOptions::limits` les règlent
  pour un monde et pour le générateur de code. Nouveaux : `checkLimits`, `VfxWorld::config`,
  `FluidGridDesc::validGrid`, `AttributeLayout::kMaxCapacity` / `streamWords`, et un argument
  `VfxLimits` facultatif à `validateEmitter` / `validateSystem`.
- **Comportement (B1)** : `VfxWorld::spawn` valide l'effet et rend une poignée invalide si
  `validateSystem` signale une erreur ; son nouveau `Status*` facultatif dit pourquoi. Ces effets
  étaient créés auparavant. `FluidGridDesc::cellCount` et `eventBufferCapacity` s'arrêtent à
  0xFFFFFFFF au lieu de déborder.
- **Événements (B2)** : `VfxWorld::tick` livre les événements d'un effet une fois que tous les
  effets ont avancé, et non plus au milieu de la simulation, dans le même ordre.
  `IVfxEventSink::onVfxEvents` peut créer, détruire ou déplacer des effets : un nouvel effet
  commence au `tick` suivant, un effet détruit ne livre plus rien, `tick` lui-même est ignoré.
- **Sous-émetteurs (B3)** : les événements d'un parent sont ramenés dans le repère de simulation de
  l'enfant (`CpuStepContext::parentToSim`, `GpuFrameConstants::parentToSim`). Les étincelles « monde
  » d'une fusée « locale » naissaient à l'origine du monde, et inversement.
- **Contrat GPU (B3)** : `GpuFrameConstants` passe de 208 à 224 octets : les shaders générés et
  compilés par une version précédente sont à régénérer (les caches de la bibliothèque le font
  seuls).
- **Sous-émetteurs (B4)** : un enfant ne lit les événements de son parent que si celui-ci a avancé
  depuis. Un parent en pause, arrêté ou ralenti (`CullBehavior`) faisait renaître ses enfants à
  chaque `tick`, sur le processeur comme sur la carte (`GpuFrameConstants::eventSpawnParams.y` vaut
  alors 0).
- Les valeurs de modules changées en jeu (`setParam()`, ou un champ écrit via `VfxWorld::system()`)
  arrivent maintenant à la carte graphique : l'extension Cyveyl compare les valeurs aux dernières
  envoyées et les copie dans la file du GPU, sans toucher aux images en cours. De même pour les
  sources, les réglages et le rendu volumique d'un fluide, côté GPU comme côté processeur (le monde
  n'appelait jamais `CpuFluidSim::setDesc()`). La taille d'une grille ne peut toujours pas changer
  pendant qu'elle joue. Nouveautés : `CyveylVfxExtensionStats::valueUploads`, une surcharge `const`
  de `VfxWorld::system()`. (B5)
- Des effets identiques lancés au même moment sont tous dessinés par l'extension Cyveyl : les
  shaders et les pipelines sont maintenant communs à tous les effets de même source, au lieu d'être
  enregistrés à nouveau (ce qui détruisait ceux de l'effet précédent). Les fichiers de shader sont
  nommés par une empreinte de leur source. (B6)
- Sur la carte graphique (extension Cyveyl), le parent d'un émetteur `SpawnFromEvents` et le fluide
  de `SampleFluidVelocity` sont recherchés à chaque pas : un enfant déclaré avant son parent, ou
  dont le parent ou le fluide était en pause à l'apparition de l'effet, ne reste plus sans
  évènements ni vent. (B7)
- L'extension Cyveyl libère la mémoire GPU d'un effet dès qu'il est détruit (après les images en
  cours) ; elle gardait tout jusqu'à `onUnregister()`. Un effet qui ne peut pas être créé libère ce
  qu'il avait alloué, est ignoré jusqu'à sa destruction, et n'arrête plus ni les effets suivants ni
  l'image : `recordPasses()` réussit, voir `stats().failedEffects`, `lastError()` et
  `retryFailedEffects()`. Un effet détruit entre le tick et l'image est ignoré. (B8)
- Les effets GPU avancent d'un pas par tick, quelle que soit la cadence d'image : une image sans
  tick ne refait plus le pas, plusieurs ticks entre deux images sont tous exécutés dans l'ordre (les
  premiers, avec leurs apparitions et déplacements d'origine, étaient perdus), et les pas d'une
  image abandonnée (`onFrameDiscarded()`) sont exécutés par la suivante. Nouveautés :
  `VfxWorld::queueGpuFrames()`, `consumeGpuFrames()`, `tickCount()`,
  `VfxWorldConfig::maxQueuedGpuTicks` (8), `GpuEmitterFrame::worldTick` et `simOrigin`,
  `GpuFluidFrame::worldTick`, `EmitterRuntimeInfo::active`, `VfxWorldStats::droppedGpuFrames`. Sans
  `queueGpuFrames(true)`, que demande l'extension Cyveyl, `gpuFrames()` ne contient toujours que le
  dernier tick. (B9)
- Le dessin ne dépend plus d'un pas exécuté dans la même image, et les lumières et instances TLAS
  fournies à Cyveyl suivent la caméra à chaque image. (B9)
- `VfxWorld::simulationOrigin()` et `EmitterRuntimeInfo::simOrigin` donnent l'origine à laquelle les
  particules se rapportent maintenant : entre un changement d'origine et le pas suivant, ils
  renvoyaient déjà la nouvelle, trop tôt. (B9)
- Les collisions par lancer de rayon (`RayQueryCollision` sur la carte graphique) rebondissent selon
  la vraie normale du triangle touché, et sur le plus proche : les particules repartaient d'où elles
  venaient, parfois à cause d'un triangle caché. Position au contact comme côté processeur : la
  sphère est posée sur la surface selon cette normale. Les shaders générés sont à recompiler
  (l'extension le fait). (B10)
- Le nom d'un émetteur n'arrive plus dans la ligne de commande de slangc, ni dans les noms de
  fichiers des caches de shaders, ni dans la source générée : un nom lu dans un fichier d'effet
  pouvait lancer une commande, écrire hors du cache ou casser le shader. `compileWithSlangc` lance
  le compilateur sans passer par l'interpréteur de commandes (les arguments sont transmis tels
  quels) et met sa sortie en place en une seule fois : deux processus peuvent partager un cache. Les
  shaders en cache portent le hash de leur source et de la bibliothèque de shaders (nouvelle
  fonction `shaderLibraryDigest`), des émetteurs identiques de noms différents les partagent ; les
  anciens fichiers du cache ne sont plus lus et peuvent être supprimés. (B11)
- Les lieux portés par les modules d'un émetteur « monde » (tourbillon, attracteur, champ de
  vecteurs, boîte, plan de collision) restent en place quand l'origine mobile se déplace, côté
  processeur et dans les shaders générés ; ce sont des positions dans le monde, comme c'était déjà
  le cas avant le premier déplacement de l'origine. Un émetteur « monde » peut aussi lire les
  fluides de son effet : la grille est autour de l'effet quel que soit l'espace de l'émetteur
  (l'avertissement `fluid-local-space` disparaît). `GpuFrameConstants` passe à 256 octets
  (`worldToSim`, `systemToSim`), nouveau `CpuStepContext::systemToSim` ;
  `IVfxVelocityField::sampleVelocity` reçoit une position relative à l'effet (sans changement pour
  les émetteurs « locaux »). Les shaders générés sont à recompiler. (B12)
- Chaque exemplaire d'un effet a sa propre origine mobile, qui le suit (`spawn`, `setPosition`) :
  loin de l'origine absolue, les émetteurs « monde » sont précis sans caméra, par exemple sur un
  serveur, et leurs particules sont les mêmes quel que soit le point de vue. **Changement de
  comportement :** `setCamera` et `rebaseOrigin` ne déplacent plus de particules, `floatingOrigin()`
  n'est plus leur référence (lire `simulationOrigin()`, comme avant), et `VfxWorldStats::rebases`
  compte les déplacements des origines des exemplaires. `VfxWorldConfig::originPerInstance = false`
  rend l'origine unique qui suit la caméra. (B13)
- Les horloges des émetteurs et des fluides ne dérivent plus : le débit devenait faux au bout de
  trois heures, et un émetteur s'arrêtait après six jours. À partir de 1024 s elles tournent en f64
  (`EmitterSpawnState::preciseTime`, `advanceClock`) ; avant, les résultats sont inchangés au bit
  près. (B14)
- `VfxWorld::tick()` répartit les effets entre les fils de `VfxWorldConfig::jobs` : 400 effets de
  500 particules, 3,6 ms par pas avant quel que soit le nombre de fils, maintenant 2,6 ms avec 2,
  0,8 ms avec 8, 0,5 ms avec 24. Mêmes résultats au bit près, et événements toujours livrés dans
  l'ordre sur le fil appelant. `IVfxPhysicsCollision::sweepParticles` peut être appelée par
  plusieurs effets en même temps (elle l'était déjà par les morceaux d'un gros émetteur). Nouveau
  `CpuFluidSim::setJobSystem`. (O1)
- Lancer un effet ne le copie plus en entier et n'alloue plus ses simulateurs (O2).
  `VectorField3D::data` et `InitMeshSurface::triangles` sont maintenant des `SharedArray<Vec3>`
  (`cynebyr/core/SharedArray.h`) : même usage qu'un `std::vector`, partagé par les copies tant
  qu'aucune n'est modifiée. `VfxWorld` garde les simulateurs des effets détruits pour les suivants,
  jusqu'à `VfxWorldConfig::spareSimulatorBytes` (64 Mo ; 0 pour ne rien garder). Le tampon
  d'événements contient au plus un événement de chaque sorte par particule. Création + destruction :
  100 000 particules 1 190 -> 3,4 µs, 20 000 particules 239 -> 3,4 µs ; copie d'un champ de vecteurs
  64^3 370 -> 0,1 µs. Résultats identiques, au bit près. API : le code qui prend ces deux champs
  comme `std::vector` doit prendre un `SharedArray` ou un `std::span`.
- Extension Cyveyl : un effet démarre sans à-coup (O3). Les tampons des effets finis servent aux
  suivants (jusqu'à `CyveylVfxExtensionConfig::spareBufferBytes`, 256 Mo ; 0 pour ne rien garder),
  leur premier contenu est écrit par l'image elle-même au lieu d'environ 17 envois bloquants, ce
  qu'un effet n'utilise pas n'a plus de tampon, et les maillages et champs de vecteurs tiennent dans
  un seul tampon pour tous les effets qui ont les mêmes. `CyveylVfxExtension::prepare(system,
  instances)`, à appeler au chargement, compile les shaders et réserve la mémoire. Première image
  d'un effet (couche de validation active) : 100 000 particules 2,7 -> 0,16 ms, champ de vecteurs
  64^3 5,3 -> 0,14 ms, fumée et feu 3,9 -> 0,5 ms ; un champ 64^3 coûtait aussi 3 ms à chaque image,
  contre 0,13 ms. Nouvelles statistiques `createdBuffers` et `spareBytes` ; `packParams()` sans les
  gros tableaux.
- `VfxWorld::isFinished(handle)` : plus rien ne peut naître et il ne reste rien de l'effet, ni
  particule ni fumée (A1). `setAutoDestroy(handle, true)`, ou `VfxWorldConfig::autoDestroy` pour
  tous, le retire à la fin du tick qui le termine, après ses derniers événements. Sur la carte, sans
  rien relire : quand les dernières particules possibles ont vécu leur durée. Un effet en boucle
  finit quand ses cadences passent à 0 ; un effet en pause à cause de la distance n'est pas fini.
  Nouveau dans `VfxEmitter.h` : `spawnTimelineOver()`, `longestLifetime()`.
- Un effet peut être tourné et agrandi (A2) : `VfxWorld::setRotation(handle, quaternion)`,
  `setScale(handle, facteur)`, `instancePlacement(handle)` ; le nouveau `VfxPlacement` est dans
  `cynebyr/core/Placement.h`. C'est le même effet, vu tourné et plus grand, au même rythme :
  naissances, vitesses, tailles, forces, places des modules, grilles de fluide, fumée dessinée,
  rayon d'élimination. La gravité et le vent gardent leur direction dans le monde. Les particules
  d'un émetteur Local tournent avec lui ; celles d'un émetteur World naissent tournées et agrandies,
  puis restent telles quelles. Le processeur et la carte font la même chose. Un effet ni tourné ni
  agrandi donne exactement les mêmes particules qu'avant. Pour les moteurs de rendu :
  `GpuFrameConstants` passe à 304 octets (`rotation`, `turn`, `eventTurn`, le `w` de `originShift`,
  `emitterOrigin` et `parentToSim`, drapeaux `CYN_FRAME_FLAG_PLACED`, `_PLACED_MODULES`, `_TURNED`,
  `_EVENTS_TURNED`) : les shaders sont à régénérer. `GpuVolumeRenderDesc` est dans les axes et les
  unités de l'effet. Nouveaux `CpuStepContext::placement`, `change`, `parentChange`,
  `CpuFluidSim::setRotation()`, `CpuParticleSim::defaultSize()` ; `packFluidGridDesc()` et
  `GpuFluidSimulation::recordStep()` prennent la rotation.
- Les tirs d'une rafale sont comptés par une division et non plus un par un (B15) : une rafale sans
  fin à intervalle minuscule figeait `tick()`. L'intervalle le plus court est 0,1 ms
  (`kMinBurstInterval`) ; le validateur avertit en dessous. Bornés aussi : les particules demandées
  par un événement (un `countPerEvent` de plusieurs milliards figeait le processeur, et ne donnait
  rien sur la carte), et les nombres au-delà de 32 bits. Les nombres de particules des autres effets
  ne changent pas.
- Un pas qui couvre plusieurs boucles d'un émetteur tire les rafales de toutes, et plus seulement
  celles de la première et de la dernière (B16) : 10 particules par boucle de 0,1 s en donnaient 60
  en 3 s avec un pas de 0,5 s, et en donnent 300 quel que soit le pas. Visible avec
  `CullBehavior::TickLowRate` et après une longue image. Une boucle dure au moins 0,1 ms.
- `PhysicsCollision` sur la carte (tampon de profondeur) considère les surfaces pleines sur 50 cm
  derrière ce qui est vu, comme `DepthCollision` par défaut, et non plus 0,5 cm, et arrête les
  particules à leur `radius` (B17). Le code des émetteurs qui ont un de ces modules change. Sans
  effet dans Cyveyl tant qu'il ne fournit pas sa profondeur.
- `CullBehavior::Kill` tue aussi les particules des émetteurs de la carte (B18) : elles revenaient
  figées quand l'effet était de nouveau à portée. Le premier pas qui suit porte l'ordre
  (`CYN_FRAME_FLAG_CLEAR`, lu par les shaders générés, à régénérer) ; un moteur de rendu n'a rien à
  faire. Un effet simulé au ralenti (`TickLowRate`) est dessiné à chaque image, depuis B9.
- Une rafale qui ne revient pas n'est plus perdue quand son heure vient alors que rien ne peut
  naître (B19) : budget processeur atteint, effet à un niveau de détail dont le `spawnRateScale` est
  0. Elle attend, aussi longtemps que ses particules auraient vécu, et l'effet aussi avant
  `isFinished()` ; les rafales qui reviennent gardent leur rythme. De même pour les rafales des pas
  de la carte abandonnés faute d'être joués (`maxQueuedGpuTicks`), qui viennent avec le pas suivant
  (`GpuEmitterFrame::onceSpawned`). Une rafale réduite par la distance ou le budget garde au moins
  une particule.
- La place réservée aux pas de la carte dépend des effets vivants (B20). Elle grandissait à chaque
  effet créé, même quand d'autres étaient détruits : 4,5 Mo étaient recopiés à chaque création au
  bout de 20 000.
- Tout réglage doit être un nombre fini (B21) : le validateur refuse les autres (« not-finite »)
  dans les modules, les émetteurs, les fluides et les paramètres, donc `VfxWorld::spawn()` aussi. Un
  débit infini était accepté et donnait un effet sans particules, ou en demandait 4 milliards.
  Seules les distances des niveaux de détail et `boundsRadius` peuvent être infinies (« jamais »).
  `setParam()` et `setModuleField()` refusent une telle valeur et ne changent rien. Les limites d'un
  champ de vecteurs doivent avoir une taille. Les valeurs d'un champ et les triangles d'un maillage
  ne sont pas vérifiés.
- `VfxInstanceHandle::value` et `VfxEvent::instance` ont 64 bits au lieu de 32 (B22), dont 32
  comptent les effets créés à la même place : la poignée d'un effet détruit redevenait valide pour
  un autre au bout de 4096, soit quelques minutes de tir. Changement d'API pour le code qui copie la
  valeur dans 32 bits ; `VfxEvent` garde sa taille (son champ `reserved` disparaît).
- Les tailles d'un effet en cours sont celles de son `spawn()` (B23), quoi que le jeu écrive ensuite
  dans `VfxWorld::system()` : `capacity`, `maxPerFrame` des événements, `maxSpawnsPerFrame`,
  dimensions d'un fluide ; et `maxLights`, `ribbonCount` et `maxSegments` une fois son shader
  généré. Moins est pris en compte pour les cinq derniers, plus ne l'est pas. Elles étaient relues à
  chaque pas alors que les tampons gardaient leur taille : une `capacity` plus grande faisait
  disparaître les particules dans Cyveyl, des événements dépassaient leur tampon, et plus de
  naissances par événement donnaient le même identifiant à plusieurs particules, sur le processeur
  aussi. Pour un moteur de rendu : allouer selon `frame.w` et `emitter.w` du premier
  `GpuFrameConstants`, et `dims` du premier `GpuFluidGridDesc`, qui ne changent pas. Les autres
  réglages d'un fluide dont on change les dimensions sont maintenant suivis.
- `EventReadbackRing::drain()` livre les images en attente dans leur ordre (B24) : quand deux
  étaient prêtes, la plus récente pouvait sortir la première.
- Après un rebond sur un `PlaneCollision`, le trajet d'une particule est toujours suivi depuis
  l'endroit où elle était avant le pas (B25), pour `IVfxPhysicsCollision` sur le processeur et pour
  `RayQueryCollision` sur la carte. Il était recalculé avec la vitesse d'après le rebond, donc
  depuis le dessous du plan : 108 particules sur 500 traversaient un mur posé sur le sol.
  `cynRayQueryCollide()` prend cette position à la place de la durée du pas, et le code généré des
  émetteurs qui ont un `RayQueryCollision` change.
- `saveVfxSystem()` écrit un autre fichier à côté de l'asset, puis le met à sa place (B26) : une
  erreur, un disque plein ou un plantage laisse l'ancien effet entier, et qui lit le fichier pendant
  ce temps reçoit l'ancien effet ou le nouveau, jamais un morceau. Une erreur d'écriture qui
  n'apparaît qu'à la fermeture du fichier est signalée. Sous Windows l'appel est refusé, après
  quelques essais, si un programme garde l'ancien fichier ouvert. `loadVfxSystem()` ferme le fichier
  avant de le décoder.
- `compileWithSlangc()` n'efface plus l'ancien résultat avant de lancer le compilateur (B11) : de
  deux jeux qui partagent un cache de shaders, l'un pouvait perdre le shader qu'il venait de
  compiler, puis l'effet. Le même shader compilé à nouveau est laissé en place. Si un programme
  garde le résultat ouvert alors qu'un autre shader doit le remplacer, sous Windows, l'appel signale
  une erreur ; il réussissait avec l'ancien shader.
- Le dessin dans Cyveyl est complet (A3). `BindSprite::blend` et `BindRibbon::blend` : additif comme
  avant (`kBlendAdditive`, la valeur par défaut) ou fumée opaque (`kBlendAlpha`), triée de l'arrière
  vers l'avant sur la carte. Les rubans sont dessinés, d'un seul tenant par-dessus les particules
  mortes avant de plus anciennes, de même que les particules mesh, opaques, éclairées par le soleil
  de la scène. `CyveylVfxExtension::setMaterial()` donne la texture d'un `materialId`, `setMesh()`
  les triangles d'un `meshId` ; nouveau `BindMesh::materialId`. Les événements des émetteurs Hybrid
  arrivent à `VfxWorldConfig::events` quelques images plus tard, comme ceux d'un émetteur du
  processeur ; par pas, au plus `maxEventsPerStep`, les impacts les plus forts. Nouveautés :
  `VfxWorld::postEvents()`,
  `VfxWorldConfig::maxPostedEvents`, `VfxWorldStats::droppedEvents`,
  `CyveylVfxExtensionConfig::renderRibbons`, `renderMeshes`, `maxEventsPerStep` et `depthFormat`,
  statistiques `ribbonDraws`, `meshDraws`, `sortedEmitters`, `readEvents`, `droppedEvents`, erreur
  `blend` du validateur.
- **Changements de comportement (A3)** : dans Cyveyl, les sprites sont cachés par les surfaces placées
  devant eux et s'estompent à leur contact (`softness`) ; on les voyait à travers les murs. Les effets
  sont dessinés du plus lointain au plus proche, et non plus dans l'ordre où ils ont été créés. Rien
  n'est dessiné dans les images stéréo, dont l'extension n'a jamais géré les deux couches. Les
  `BindRibbon` et
  `BindMesh` existants apparaissent ; `renderRibbons` et `renderMeshes` les coupent.
- L'extension Cyveyl demande Cyveyl 2.7 (Cyprisme 0.9, CySkalyr 0.12.1, CySokl 0.4), dont les structures ont changé
  (A3) : une extension compilée contre un Cyveyl antérieur doit être recompilée.
- Format de fichier (A3) : version inchangée. Les nouveaux champs sont enregistrés par leur nom : les
  anciens fichiers donnent le même aspect qu'avant, et un CyNebyr antérieur lit les nouveaux sans ces
  champs. Les shaders générés changent (l'extension les refait). `GpuRenderConstants` garde sa taille,
  ses champs `params` et `reserved` servent ; nouveaux `CYN_TABLE_SORT_*`, `CYN_RENDER_FLAG_*`.

## 2.0.2 — CySokl 0.3.1, CySkalyr 0.12, Cyveyl 2.3 et CyInsightLib 0.1.1

- **Dépendances** : CySokl 0.3.1 et CySkalyr 0.12 (`find_package` / `find_dependency` ; 2.0.1
  exigeait 0.2 et 0.10). Ni l'API ni les résultats de CyNebyr ne changent : chaque observable
  simulé garde ses bits.
- L'extension Cyveyl exige Cyveyl 2.3 (Cyprisme 0.8) : la 2.3.0 a modifié le stockage de
  `Renderer`, `GpuScene` et `TextureManager`, et son paquet n'accepte que les demandes 2.3.x. Une
  extension compilée contre un Cyveyl antérieur doit être recompilée.
- Le suivi optionnel fixe CyInsightLib 0.1.1 (tag `v0.1.1`, dépôt désormais public) et exige
  0.1.1 d'un paquet installé.
- Instrumentation optionnelle `CYNEBYR_TRACE` par le runtime partagé commun CyInsightLib de
  l'application : portées monde/CPU/fluides/compilateur/assets/enregistrement GPU, compteurs
  et journaux d'échec.
- Les exemples et exécutables de test peuvent capturer vers `CYNEBYR_TRACE_FILE` ; les bibliothèques
  ne possèdent ni session ni fichier. Le mode OFF ne dépend pas de CyInsightLib. Les dépendances
  ne sont pas instrumentées.
- Guide de suivi anglais/français dans le manuel CyDoc 0.2.0.
- Niveau CPU : CyNebyr choisit son niveau SIMD sous `cysokl::activeCpuBackend()`, donc
  `CYSOKL_MAX_CPU_BACKEND` (ou `cysokl::setMaxCpuBackend`) le plafonne comme toute autre
  bibliothèque Cyngine ; `CYNEBYR_SIMD=<niveau>` force toujours un niveau.
- Manuel local complet anglais/français (`Documentation/Documentation.html`), CyDoc 0.2.0.
- `tests/data/fingerprints.txt` ne change que sur les sources Slang générées, dont l'en-tête
  porte la version.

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
