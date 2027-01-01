# Développement

## Compiler

Ubuntu 22.04 ou plus récent :

```sh
sudo apt install g++ cmake ninja-build libboost-dev
cmake -S . -B build -G Ninja
cmake --build build
```

La première configuration télécharge dbcppp et JSON for Modern C++, aux versions figées dans `CMakeLists.txt`.

## Tester

```sh
ctest --test-dir build --output-on-failure
```

Les tests d'émission créent un `vcan` jetable dans un espace réseau isolé, avec `unshare`. Ils ne voient aucune interface de la machine, et ne peuvent donc pas émettre sur un vrai bus. Le module `vcan` du noyau doit être chargé : `sudo modprobe vcan`.

Un test sans `vcan`, ou sans navigateur de test, apparaît comme `Skipped`. Il n'est jamais compté comme réussi.

Le parcours dans le navigateur demande un outil de plus :

```sh
cd tests/web
npm ci
npx playwright-core install chromium-headless-shell
```

Variantes utiles :

| Option de CMake | Effet |
| --- | --- |
| `-DCRAFTCAN_SANITIZE=ON` | ASan et UBSan |
| `-DCRAFTCAN_WERROR=ON` | Un avertissement arrête la compilation |
| `-DCRAFTCAN_FUZZ=ON -DCMAKE_CXX_COMPILER=clang++` | Construit seulement le fuzzer des parseurs |

## Organisation du code

| Dossier | Rôle | Dépend de |
| --- | --- | --- |
| `src/service` | Bus, capture, rejeu, sûreté, fichiers de trace. Ne connaît ni le DBC ni les signaux. | rien d'autre |
| `src/analysis` | DBC, modifications, compteurs et checksums | `service/frame.hpp` |
| `src/app` | Serveur local et commandes, voir [protocole.md](protocole.md) | les deux |
| `web` | Interface, intégrée à l'exécutable | le protocole |

Toute émission passe par `Channel::replay_loop`, dans `src/service/channel.cpp`. C'est le seul endroit à relire pour savoir quand une trame peut partir.
