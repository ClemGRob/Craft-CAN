# Craft CAN

Craft CAN est un outil libre pour capturer, décoder, modifier et rejouer des trames CAN et CAN FD.

> **État du projet :** en conception. Aucune fonction n'est encore disponible. Ce document décrit ce que l'outil doit faire.

## À quoi ça sert

Le cas d'usage principal est de remplacer des capteurs par une trace enregistrée. On capture le bus, on débranche les capteurs, puis Craft CAN émet leurs trames à leur place, telles quelles ou modifiées.

Le parcours complet est le suivant : capturer ou importer une trace, l'explorer, la décoder, la modifier, la rejouer, puis comparer le résultat à l'original. Craft CAN conserve le lien entre la trace d'origine, les modifications appliquées et la trace obtenue au rejeu.

Craft CAN ne cherche pas à remplacer CANoe. La simulation complète de calculateurs, les bus LIN, FlexRay et Ethernet, et la calibration XCP sont hors périmètre.

## Fonctions prévues

### Visualiser

Les mêmes vues servent en direct et sur une trace enregistrée : trames brutes, messages regroupés par ID avec leur période, signaux décodés et graphiques temporels. Des filtres permettent d'isoler les messages utiles.

### Modifier

Une trame se modifie en octets ou en signaux décodés. Un message peut contenir un compteur ou un checksum : Craft CAN les recalcule après la modification. L'algorithme se configure par message et se vérifie sur la trace d'origine. Les messages authentifiés par une clé secrète ne peuvent pas être recalculés.

### Rejouer

L'utilisateur choisit les messages à rejouer et les signaux à modifier. Une trame CAN part toujours entière : les signaux non modifiés gardent la valeur de la trace. Le rejeu suit le timing d'origine ou une cadence définie.

### Comparer

La courbe d'origine et la courbe obtenue s'affichent sur le même graphe. Elles sont calées sur le début du rejeu, avec un décalage réglable à la main.

### Configurer les canaux

Le débit, le mode CAN ou CAN FD et l'écoute seule se règlent par canal. Un voyant indique l'état du bus : OK, erreurs ou bus-off.

### Importer et exporter

Les formats visés sont ASC, BLF, TRC, candump et CSV.

## Émission et sûreté

Émettre sur un bus peut déclencher un mouvement ou une réaction du système branché. Craft CAN applique donc les règles suivantes :

- Chaque canal démarre en écoute seule.
- L'émission demande un armement explicite.
- Un arrêt d'urgence est toujours accessible.
- Le rejeu s'arrête si la liaison avec le PC est perdue.
- Un avertissement s'affiche si un ID à rejouer est déjà émis sur le bus.

Ces protections sont logicielles. Elles ne remplacent pas un arrêt d'urgence matériel.

## Mode local et mode distant

En mode local, les interfaces CAN sont branchées sur le PC.

En mode distant, elles sont branchées sur une Raspberry Pi placée près du système et reliée au PC par Wi-Fi. La Raspberry Pi gère les bus, l'horodatage, l'enregistrement et le rejeu. Le timing ne dépend donc pas du Wi-Fi, et l'enregistrement continue si la liaison est coupée. Le PC affiche l'interface, décode les signaux et trace les graphiques. Il peut ainsi analyser une trace sans la Raspberry Pi.

Le même service de capture et de rejeu tourne dans les deux modes, sur le PC ou sur la Raspberry Pi. L'interface reste identique.

La cible est de deux réseaux CAN séparés, avec jusqu'à quatre interfaces PEAK USB. Le CAN FD demande une interface compatible, par exemple une PCAN-USB FD.

Le service distant n'a pas d'authentification. Il doit rester sur un réseau Wi-Fi privé, protégé par un mot de passe.

## Étapes

1. **V1, un bus en local sous Linux :** capture, import, décodage avec un DBC existant, graphiques, modification, recalcul des compteurs et checksums, rejeu sélectif et comparaison.
2. **V2, mode distant :** passerelle Raspberry Pi et plusieurs bus.
3. **V3, éditeur DBC :** nœuds, messages, signaux, formats, facteurs, offsets, unités, valeurs nommées, commentaires et multiplexage.

## Licence

[MIT](LICENSE)
