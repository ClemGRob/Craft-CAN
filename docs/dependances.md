# Dépendances

Craft CAN est sous licence MIT. Chaque dépendance a été vérifiée avant son adoption. Les versions sont figées dans `CMakeLists.txt` et contrôlées par empreinte SHA-256.

| Dépendance | Version | Licence | Usage |
| --- | --- | --- | --- |
| [dbcppp](https://github.com/xR3b0rn/dbcppp) | 3.2.6 | MIT | Lecture de la syntaxe DBC |
| [Boost](https://www.boost.org) | 1.74 ou plus, paquet du système | BSL-1.0 | Requis par dbcppp, serveur HTTP et WebSocket avec Beast |
| [JSON for Modern C++](https://github.com/nlohmann/json) | 3.11.3 | MIT | Commandes et événements en JSON |
| [uPlot](https://github.com/leeoniya/uPlot) | 1.6.32, copie dans `web/vendor` | MIT | Graphiques |

## Choix concernant dbcppp

- Ses sources sont compilées directement. Son propre `CMakeLists.txt` impose libxml2 pour le format KCD, que Craft CAN ne lit pas.
- Craft CAN n'utilise que son parseur. Le codage des signaux dans les trames est fait dans `src/analysis/dbc.cpp`, car dbcppp tronque les valeurs au lieu de les arrondir et lit toujours au moins 8 octets.
- La position et la taille des signaux sont contrôlées avant l'appel à dbcppp, dont le comportement est indéfini pour une taille impossible.
- Le multiplexage étendu (`SG_MUL_VAL_`) n'est pas géré. Les signaux concernés sont ignorés, avec un avertissement.

Les tests utilisent aussi Node.js, qui n'est pas nécessaire pour utiliser Craft CAN. Boost 1.74 ne contient pas encore Boost.JSON, d'où le choix de JSON for Modern C++.
