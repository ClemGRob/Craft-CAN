# Craft CAN

Craft CAN est un outil libre pour capturer, décoder, modifier et rejouer des trames CAN et CAN FD.

> **État du projet :** V1 en cours. L'import d'une trace, le décodage, la modification et le rejeu sur un bus virtuel fonctionnent. Ce document décrit aussi ce qui reste à faire, suivi dans les [issues](https://github.com/ClemGRob/Craft-CAN/issues).

## Essayer

```sh
sudo apt install g++ cmake ninja-build libboost-dev
cmake -S . -B build -G Ninja && cmake --build build
./build/craft-can
```

Ouvrez ensuite <http://localhost:8640>. Pour un premier essai sans matériel, utilisez `tests/data/convoyeur.asc` et `tests/data/convoyeur.dbc`, qui sont fictifs, avec un bus virtuel :

```sh
sudo modprobe vcan
sudo ip link add vcan0 type vcan
sudo ip link set vcan0 up
```

Pour l'instant, l'émission est refusée sur toute interface qui n'est pas un `vcan`. Voir [docs/developpement.md](docs/developpement.md) pour les tests.

## À quoi ça sert

Le cas d'usage principal est de remplacer des capteurs par une trace enregistrée. On capture le bus, on débranche les capteurs, puis Craft CAN émet leurs trames à leur place, telles quelles ou modifiées.

Le parcours complet est le suivant : capturer ou importer une trace, l'explorer, la décoder, la modifier, la rejouer, puis comparer le résultat à l'original. Craft CAN conserve le lien entre la trace d'origine, les modifications appliquées et la trace obtenue au rejeu.

Craft CAN ne cherche pas à remplacer CANoe. La simulation complète de calculateurs, les bus LIN, FlexRay et Ethernet, et la calibration XCP sont hors périmètre.

## Fonctions prévues

### Visualiser

Les mêmes vues servent en direct et sur une trace enregistrée : trames brutes, messages regroupés par ID avec leur période, signaux décodés et graphiques temporels. Des filtres permettent d'isoler les messages utiles.

### Modifier

Une trame se modifie en octets ou en signaux décodés, avant le rejeu. Un message peut contenir un compteur ou un checksum : Craft CAN les recalcule après la modification. L'algorithme se configure par message et se vérifie sur la trace d'origine. Les messages authentifiés par une clé secrète ne peuvent pas être recalculés.

### Rejouer

L'utilisateur choisit les messages à rejouer et les signaux à modifier. Une trame CAN part toujours entière : les signaux non modifiés gardent la valeur de la trace. Le rejeu suit le timing d'origine ou une cadence définie.

Pour aider à choisir les messages d'un capteur débranché, Craft CAN s'appuie sur l'émetteur indiqué dans le DBC, s'il est rempli. Il compare aussi la trace au bus actuel pour repérer les ID absents.

Les valeurs rejouées ne réagissent pas aux actions du calculateur. Pour simuler des capteurs qui réagissent, il faut un programme séparé. Craft CAN peut alors observer le bus sans émettre.

### Comparer

La courbe d'origine et la courbe obtenue s'affichent sur le même graphe. La comparaison porte sur n'importe quel signal, réémis ou produit par le calculateur. Les courbes sont calées sur le début du rejeu, avec un décalage réglable à la main.

### Configurer les canaux

Le débit, le mode CAN ou CAN FD et l'état du canal se règlent par canal, depuis l'interface graphique. Un canal est en écoute seule, actif sans émission ou armé. L'état « actif sans émission » acquitte les trames, ce que l'écoute seule ne fait pas. Un voyant indique l'état du bus : OK, erreurs ou bus-off. Sous Linux, un bus virtuel (`vcan`) s'utilise comme un vrai canal, sans matériel.

### Importer et exporter

Les formats visés sont ASC et candump en V1, puis TRC et CSV en V2b. Un fichier BLF se convertit d'abord en ASC, par exemple avec python-can.

## Émission et sûreté

Émettre sur un bus peut déclencher un mouvement ou une réaction du système branché. Craft CAN applique donc les règles suivantes :

- Chaque canal démarre en écoute seule.
- L'émission demande un armement explicite.
- Un arrêt d'urgence est toujours accessible.
- Le rejeu s'arrête si la liaison avec le PC est perdue.
- À l'arrêt, Craft CAN cesse d'émettre et n'envoie aucune valeur de repli.
- Si un ID à rejouer est déjà émis sur le bus, le rejeu est bloqué jusqu'à la confirmation de l'utilisateur.

Ces protections sont logicielles. Elles ne remplacent pas un arrêt d'urgence matériel. Craft CAN ne gère pas la réaction du calculateur à la perte des trames.

## Mode local et mode distant

En mode local, les interfaces CAN sont branchées sur le PC. La V1 fonctionne sous Linux, et la V2b ajoute Windows.

En mode distant, elles sont branchées sur une Raspberry Pi placée près du système et reliée au PC par Wi-Fi. La Raspberry Pi gère les bus, l'horodatage, l'enregistrement et le rejeu. Le timing ne dépend donc pas du Wi-Fi, et l'enregistrement continue si la liaison est coupée. Le PC affiche l'interface, décode les signaux, trace les graphiques et prépare la trace à rejouer. Il peut ainsi analyser une trace sans la Raspberry Pi.

Le même service de capture et de rejeu tourne dans les deux modes, sur le PC ou sur la Raspberry Pi. L'interface reste identique.

La cible est de deux réseaux CAN séparés, avec jusqu'à quatre interfaces PEAK USB. Le CAN FD demande une interface compatible, par exemple une PCAN-USB FD.

Le service n'écoute qu'en local. L'accès distant passe par un tunnel SSH, et un seul client pilote le service à la fois. Le système doit rester sur un réseau Wi-Fi privé, protégé par un mot de passe.

## Étapes

1. **V1, un bus en local sous Linux :** capture, import, décodage avec un DBC existant, graphiques, modification, recalcul des compteurs et checksums, rejeu sélectif et comparaison.
2. **V2a, mode distant :** passerelle Raspberry Pi et plusieurs bus.
3. **V2b, Windows et formats :** interfaces PEAK branchées directement sur un PC Windows, variantes sous forme de règles et formats TRC et CSV.
4. **V3, éditeur DBC :** nœuds, messages, signaux, formats, facteurs, offsets, unités, valeurs nommées, commentaires et multiplexage.

## Licence

[MIT](LICENSE)
