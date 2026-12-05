---
id: licenses
title: Licences et composants
description: Identifier la licence de l'application et le rôle des dépendances natives, optionnelles et documentaires.
section: Référence
parent: overview
order: 100
sourceRevision: 3
---

## Application {#application}

CyNebyr utilise la licence MIT, copyright © 2026 MrMybal CyberAlien. Conserver ses
mentions de copyright et d'autorisation lors d'une redistribution. Le texte
complet accompagne les sources dans `LICENSE` et ce manuel dans
`DocData/licenses/CyNebyr.LICENSE.txt`.

## Composants {#components}

| Bibliothèque · source | Licence · conditions | Utilisation / périmètre |
| --- | --- | --- |
| [CySokl](https://github.com/MrMybal/CySokl) | MIT, voir son LICENSE distribué | Types de base, hachage et détection CPU requis |
| [CySkalyr](https://github.com/MrMybal/CySkalyr) | MIT, voir son LICENSE distribué | Mathématiques et types de coordonnées requis |
| [Cyveyl](https://github.com/MrMybal/Cyveyl) | MIT, voir son LICENSE et ses notices de dépendances distribués | Intégration de rendu optionnelle |
| [volk](https://github.com/zeux/volk) | MIT | Exécuteur Vulkan optionnel sans fenêtre, sources incluses |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | Apache-2.0 OR MIT | En-têtes Vulkan optionnels, sources incluses |
| [Slang](https://github.com/shader-slang/slang) | Apache-2.0 WITH LLVM-exception ; conserver ses notices tierces | Compilateur de shaders externe optionnel, non inclus par CyNebyr |
| [CyDoc 0.2.0](https://github.com/MrMybal/CyDoc/tree/v0.2.0) | MIT | Lecteur de ce manuel et chaîne de génération |
| [CyInsightLib 0.1.1](https://github.com/MrMybal/CyInsightLib/tree/v0.1.1) | MIT | Runtime partagé optionnel pour instrumenter CyNebyr |
| [marked](https://github.com/markedjs/marked) | MIT | Compilation Markdown à la génération |
| [Prism](https://github.com/PrismJS/prism) | MIT | Coloration du code à la génération |
| [esbuild](https://github.com/evanw/esbuild) | MIT | Assemblage du lecteur à la génération |

`third_party/manifest.json` précise les révisions et fichiers inclus. Les notices
complètes restent sous `third_party/licenses/`. Conserver les notices des
dépendances installées séparément et des paquets de rendu optionnels. Ce tableau
est un index, pas un remplacement de leurs conditions complètes. La licence de
CyDoc ne détermine pas celle de CyNebyr.
