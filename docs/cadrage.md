# Craft CAN : document de cadrage

Ce document rassemble ce qui a été établi sur le projet, y compris le choix de la stack technique. Il se lit sans autre contexte.

**État au 1er janvier 2027 :** le dépôt contient une licence MIT et un README. Aucun code n'est écrit. La stack technique est choisie (section 6).

## 1. Le projet en bref

Craft CAN est un outil libre pour capturer, décoder, modifier et rejouer des trames CAN et CAN FD.

**Cas d'usage principal :** remplacer des capteurs par une trace enregistrée. On capture le bus, on débranche les capteurs, puis Craft CAN émet leurs trames à leur place, telles quelles ou modifiées.

**Parcours complet :** capturer ou importer, explorer, décoder, modifier, rejouer, comparer.

**Ce qui distingue l'outil :** ce parcours tient dans une seule application, avec un lien conservé entre la trace d'origine, les modifications et le résultat du rejeu. Il fonctionne aussi à distance, avec une Raspberry Pi placée près du système.

Les outils de référence sont CANoe, CANalyzer, SavvyCAN, CANgaroo, BUSMASTER, PCAN-View/Explorer, Kvaser CanKing et Vehicle Spy. Craft CAN reprend certaines de leurs fonctions, sans chercher à tous les remplacer.

## 2. Exigences fonctionnelles

### Visualisation

- Les mêmes vues servent en direct et sur une trace enregistrée.
- Vues : trames brutes, messages regroupés par ID, signaux décodés, graphiques temporels.
- Informations par ID : activité, fréquence, période.
- Filtres et repérage des événements intéressants. La notion d'« événement intéressant » reste à définir.

### Modification

- Une trame se modifie en octets ou en signaux décodés.
- Les modifications se préparent avant le rejeu. Elles ne changent pas pendant qu'il tourne.
- La variante s'enregistre séparément. La trace d'origine n'est jamais écrasée.
- En V1, la variante est une copie modifiée qui garde la référence de la trace d'origine. En V2b, elle devient une liste de règles, avec l'empreinte de la trace d'origine.
- Les compteurs et checksums sont recalculés après modification.
- Le DBC ne décrit généralement pas l'algorithme de checksum. Il se configure donc par message, parmi des algorithmes courants.
- L'outil vérifie l'algorithme choisi sur la trace d'origine avant le rejeu.
- Limite connue : un message authentifié par une clé secrète ne peut pas être recalculé.

### Rejeu

- L'utilisateur choisit les messages à rejouer. Un message est identifié par son canal, son ID et son type (11 ou 29 bits).
- Si le DBC indique l'émetteur des messages, l'outil propose les ID d'un capteur. Ce champ n'est pas toujours rempli.
- L'outil compare la trace au bus actuel. Les ID absents sont des candidats au rejeu, les ID présents sont en conflit.
- Dans un message rejoué, l'utilisateur choisit les signaux à modifier. Les autres gardent la valeur de la trace, car une trame CAN part toujours entière.
- Le rejeu suit le timing de la trace ou une cadence définie, avec une précision visée de 1 ms.
- Rejouer l'ID d'un calculateur encore branché est une erreur d'utilisation. Si un ID à rejouer est déjà émis sur le bus, l'outil bloque le rejeu jusqu'à la confirmation de l'utilisateur. L'outil ne compte pas ses propres trames.
- En fin de trace, le rejeu s'arrête. Il n'y a pas de boucle en V1.
- Limite connue : le rejeu est en boucle ouverte. Les valeurs rejouées ne réagissent pas aux actions du calculateur, et les réponses à des requêtes ne sont pas gérées.

### Comparaison

- La courbe d'origine et la courbe obtenue s'affichent sur le même graphe.
- La comparaison porte sur n'importe quel signal des deux traces : un signal réémis ou la réaction du calculateur.
- Les courbes sont calées sur le début du rejeu, avec un décalage réglable à la main.

### Canaux

- Réglages par canal : débit, CAN ou CAN FD, état du canal (voir section 3).
- Tous ces réglages se font depuis l'interface graphique, sans ligne de commande.
- Le canal est enregistré avec chaque trame dès la V1, même avec un seul bus.
- Un voyant d'état par canal : OK, erreurs, bus-off.
- Sous Linux, un bus virtuel (`vcan`) s'utilise comme un vrai canal, pour la capture comme pour le rejeu. Il ne simule ni l'acquittement, ni les erreurs, ni le débit.

### Formats de trace

L'utilisateur veut couvrir les formats courants : ASC, candump, TRC et CSV.

- V1 : ASC, le format utilisé aujourd'hui par l'utilisateur, et candump.
- V2b : TRC et CSV.
- Le BLF n'est pas lu directement. Il se convertit en ASC avant l'import, par exemple avec CANoe, CANalyzer ou python-can.

### DBC

- La V1 charge un DBC existant et décode les trames.
- L'éditeur complet vient en V3 : nœuds, messages, signaux, formats, facteurs, offsets, unités, valeurs nommées, commentaires et multiplexage.

## 3. Sûreté d'émission

Un rejeu peut provoquer une réaction physique du système branché. La sûreté est donc prioritaire.

Chaque canal a trois états :

| État | Acquitte les trames | Émet des trames |
| --- | --- | --- |
| Écoute seule | Non | Non |
| Actif sans émission | Oui | Non |
| Armé | Oui | Oui |

- Chaque canal démarre en écoute seule.
- L'état « actif sans émission » est nécessaire quand aucun autre nœud n'acquitte les trames du calculateur, par exemple après le débranchement des capteurs.
- Il est aussi nécessaire quand un autre programme émet par la même interface.
- Sous SocketCAN, quitter l'écoute seule impose de couper puis de relancer l'interface, avec des droits administrateur. Ce passage se fait donc avant l'armement.
- L'émission demande un armement explicite.
- Un arrêt d'urgence est toujours accessible.
- Le rejeu s'arrête si la liaison avec le PC est perdue. Le délai de détection reste à fixer.
- À l'arrêt d'urgence, en fin de trace ou si la liaison est perdue, l'outil cesse d'émettre. À l'arrêt d'urgence et si la liaison est perdue, il vide aussi les trames en attente. Il n'émet aucune valeur de repli.
- La réaction du calculateur à cet arrêt, ou à une trace qu'il refuse, n'est pas gérée par Craft CAN.
- Ces protections sont logicielles. Elles ne remplacent pas un arrêt d'urgence matériel.

Une personne présente sur le Wi-Fi ne doit pas pouvoir armer l'émission. Le service n'écoute donc qu'en local, et l'accès distant passe par un tunnel SSH. Le service vérifie aussi l'origine des connexions WebSocket, pour qu'un autre site ouvert dans le navigateur ne puisse pas armer l'émission. Un seul client pilote le service à la fois. Craft CAN ne développe pas sa propre authentification. Le système doit rester sur un Wi-Fi privé protégé par un mot de passe.

## 4. Architecture fonctionnelle

Le même service de capture et de rejeu tourne dans les deux modes. L'interface ne change pas.

| Mode | Interfaces CAN | Service de capture et de rejeu | Interface graphique |
| --- | --- | --- | --- |
| Local | Sur le PC | Sur le PC | Sur le PC |
| Distant | Sur la Raspberry Pi | Sur la Raspberry Pi | Sur le PC, par Wi-Fi |

**Rôle du service :** accès aux bus, horodatage, enregistrement, rejeu, timing et arrêt de sûreté.

**Rôle du PC :** affichage, configuration, pilotage, décodage DBC, graphiques et préparation de la trace à rejouer.

**Préparation du rejeu :** le PC applique les modifications et recalcule les compteurs et checksums. Le service reçoit une trace finale et l'émet sans connaître les signaux. Une trace peut aussi s'analyser sans la Raspberry Pi.

Conséquences pour le mode distant :

- Le PC envoie la trace à rejouer avant le départ. La Raspberry Pi la joue localement, car la latence du Wi-Fi varie.
- La Raspberry Pi continue d'enregistrer pendant une coupure Wi-Fi.
- L'enregistrement doit rester lisible après une coupure de courant. Le disque plein doit être détecté et signalé.
- L'interface signale les trames perdues.

## 5. Contraintes pour la stack technique

### Matériel et système

- La V1 tourne sous Linux, comme le PC de développement. La V2b ajoute Windows, avec les interfaces PEAK branchées directement sur le PC.
- SocketCAN et `vcan` n'existent pas sous Windows. Dès la V1, l'accès au bus doit donc être isolé du reste du code. Sous Windows, les interfaces PEAK passent par le pilote et la bibliothèque PCAN-Basic de PEAK.
- Le service de capture et de rejeu doit donc fonctionner sous les deux systèmes, pas seulement l'interface graphique.
- À vérifier sous Windows : la régularité du rejeu local, et le partage d'une interface PEAK entre plusieurs programmes.
- Sous Linux, configurer un canal demande des droits administrateur. Ils doivent être donnés au service une seule fois, à l'installation.
- Cible : deux réseaux CAN séparés et jusqu'à quatre interfaces PEAK USB sur la Raspberry Pi.
- Sous Linux, les interfaces PEAK USB sont prises en charge par SocketCAN, intégré au noyau.
- Le CAN FD demande des interfaces compatibles, par exemple PCAN-USB FD. La PCAN-USB classique ne le gère pas.
- Plusieurs interfaces identiques doivent garder un nom stable après un redémarrage.
- Les traces de plusieurs interfaces doivent partager une base de temps commune.
- Cette base repose sur une horloge monotone. La date d'une Raspberry Pi sans réseau peut être fausse, puis se corriger pendant une capture.
- L'alimentation USB de quatre interfaces sur la Raspberry Pi reste à vérifier.

### Volume de données

Ordre de grandeur calculé, à confirmer par des mesures. Il suppose des trames CAN classiques de 8 octets, avec un identifiant de 11 bits et un bus chargé à 100 %.

| Configuration | Trames par seconde |
| --- | --- |
| Un bus à 500 kbit/s | environ 4 500 |
| Un bus à 1 Mbit/s | environ 9 000 |
| Quatre bus à 1 Mbit/s | environ 36 000 |

Des trames plus courtes augmentent ces chiffres. Le CAN FD demande un calcul séparé.

L'interface doit donc regrouper les mises à jour au lieu de redessiner à chaque trame. Les graphiques doivent rester fluides sur de longues traces.

### Critères de choix

- Précision et régularité du rejeu sur la Raspberry Pi.
- Partage du même service entre le PC et la Raspberry Pi.
- Fonctionnement sous Linux et Windows.
- Bibliothèques existantes pour SocketCAN, PCAN-Basic, les DBC et les formats de trace.
- Fluidité de l'affichage en direct et des graphiques.
- Compatibilité des dépendances avec la licence MIT.
- Simplicité d'installation et de maintenance pour un projet personnel.

## 6. Stack technique retenue

Choix validé le 1er janvier 2027.

| Partie | Choix |
| --- | --- |
| Service et décodage | C++20, CMake |
| Accès au bus | SocketCAN en V1, PCAN-Basic sous Windows en V2b |
| Interface graphique | HTML, CSS et JavaScript sans framework au départ, dans le navigateur. Graphiques avec uPlot |
| Communication | WebSocket avec Boost.Beast : commandes en JSON, trames en binaire et par lots |
| DBC | dbcppp, ou un parseur maison s'il ne convient pas |
| Enregistrement | Fichiers candump, avec un fichier JSON pour le lien avec la trace d'origine |

- **Un seul exécutable :** il tourne sur le PC (interface, décodage, préparation du rejeu) et sur la Raspberry Pi (capture et rejeu). En mode local, le PC assure tous les rôles.
- **Décodage en C++ sur le PC :** le navigateur ne reçoit que les données à afficher. Une heure de bus à 500 kbit/s représente environ 16 millions de trames.
- **Enregistrement :** l'écriture sur le disque est forcée régulièrement, pour limiter la perte après une coupure de courant.
- **Raisons du C++ :** précision de rejeu de 1 ms et débit visé sur la Raspberry Pi.
- **Alternatives écartées :** Python, car 1 ms y est difficile à garantir sur un bus chargé. Rust, car ses bibliothèques CAN sont moins nombreuses.
- **À vérifier :** les licences des dépendances, et la précision de 1 ms par une mesure sur le matériel réel. L'USB et l'occupation du bus ajoutent leur propre variation.

## 7. Étapes

1. **V1, un bus en local sous Linux :** capture, import, décodage avec un DBC existant, graphiques, modification, recalcul des compteurs et checksums, rejeu sélectif et comparaison.
2. **V2a, mode distant :** passerelle Raspberry Pi et plusieurs bus.
3. **V2b, Windows et formats :** interfaces PEAK branchées directement sur un PC Windows, variantes sous forme de règles et formats TRC et CSV.
4. **V3 :** éditeur DBC complet.

La stack doit convenir à la Raspberry Pi (V2a) et à Windows (V2b) dès le départ, même si la V1 reste locale et sous Linux. Le code est donc compilé pour ARM64 dès la V1, pour repérer tôt une dépendance incompatible.

## 8. Hors périmètre

- Lecture directe du format BLF.
- Simulation complète de calculateurs.
- Capteurs simulés qui réagissent au calculateur. Un programme séparé s'en charge, et Craft CAN observe le bus sans émettre.
- Gestion des erreurs du calculateur.
- Bus LIN, FlexRay et Ethernet.
- Calibration XCP.
- Mode pont, où l'outil coupe le bus et modifie les trames au passage. L'idée a été étudiée puis abandonnée, car le cas d'usage consiste à débrancher les capteurs.
- Authentification et chiffrement propres à Craft CAN. L'accès distant s'appuie sur SSH.

## 9. Questions ouvertes

1. Le DBC d'un premier réseau est disponible, ce qui suffit pour la V1. Celui du second réseau existe-t-il ? Il est attendu pour la V2a. Sinon, l'éditeur DBC ou des outils de découverte des signaux devront passer avant la V3.
2. Quels sont les modèles exacts de Raspberry Pi et d'interfaces PEAK ?
3. Le second réseau utilise-t-il du CAN classique ou du CAN FD, et à quel débit ? Le DBC du premier décrit du CAN classique, avec 250 kbit/s comme valeur par défaut. Ce débit reste à confirmer sur le bus réel.
4. Faut-il rejouer les deux réseaux en même temps, et pourquoi quatre interfaces pour deux réseaux ?
5. Quels types de modification faut-il : valeur fixe, décalage, facteur, rampe, plage de temps ?
6. Après quel délai la liaison avec le PC est-elle considérée comme perdue ?
7. Un PC Windows est-il disponible pour tester la V2b avec les interfaces PEAK ?
