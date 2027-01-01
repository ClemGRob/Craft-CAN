# Protocole entre l'interface et le service

L'interface web ouvre un WebSocket sur `/ws`. Le serveur n'écoute que sur `127.0.0.1`. Il refuse la connexion si l'en-tête `Origin` ne correspond pas à l'en-tête `Host`, ou si l'adresse n'est pas locale.

Un seul client pilote à la fois. Un second client reçoit une fermeture avec le code 1013 et la raison `busy`.

## Messages

- **Commande**, du client : `{"id": 7, "cmd": "messages", ...}`. `id` est un entier positif choisi par le client.
- **Réponse** : `{"id": 7, "ok": true, "result": ...}` ou `{"id": 7, "ok": false, "error": "texte à afficher"}`.
- **Événement**, du service : `{"event": "...", ...}`.

Le client envoie `{"cmd": "heartbeat"}` toutes les 250 ms. Cette commande n'a pas de réponse. Sans aucun message du client pendant 1 s, la liaison est considérée comme perdue. L'événement `status` arrive toutes les 200 ms : son absence montre que le service ne répond plus.

Une clé de message s'écrit `{"channel": 0, "id": 167838369, "extended": true}`.

## Fichiers

`{"id", "cmd": "upload", "kind": "trace" | "dbc", "name", "size"}` annonce un fichier. Le service envoie `{"event": "upload", "received": n}`, avec `n = 0` au départ. À chaque événement, le client envoie le bloc binaire suivant, de 1 Mio au maximum, à partir de l'octet `n`. Après le dernier bloc, la réponse à la commande donne :

- pour un DBC : l'objet `dbc` de la commande `state` ;
- pour une trace : un objet de la liste `traces` de la commande `state`.

Le DBC reste en mémoire. Il n'est jamais écrit sur le disque par Craft CAN.

## Commandes d'analyse

| Commande | Paramètres | Résultat |
| --- | --- | --- |
| `state` | aucun | `{"dbc": {"name", "messages": nombre, "warnings": [texte]} ou null, "traces": [{"trace", "name", "origin": numéro ou null, "frames": nombre, "duration": secondes, "channels": [nom], "rejected_lines", "errors": [texte]}]}` |
| `messages` | `trace` | Liste triée par clé : `[{"key", "count", "period_ms": moyenne ou null, "length", "fd", "name": texte ou null, "transmitter", "comment", "signals": [{"name", "unit", "comment", "minimum", "maximum", "bits", "names": {"0": "Arrêt"}}]}]`. `signals` est vide si le message n'est pas dans le DBC. |
| `series` | `trace`, `key`, `signal`, `points` ; `from` et `to` en secondes, facultatifs | Binaire, voir ci-dessous |
| `algorithms` | aucun | `[{"name", "label", "bits"}]` |
| `verify` | `trace`, `rules` | Un objet par règle : `{"key", "counter": contrôle ou null, "checksum": contrôle ou null}`, avec un contrôle de la forme `{"checked", "mismatches", "first_mismatch": secondes ou null}` |
| `prepare` | `trace`, `rules`, `name`, `force` facultatif | `{"trace": objet trace ou null, "checks": résultat de verify}`. Sans `force`, `trace` vaut `null` si un contrôle trouve un écart sur la trace d'origine, ou n'a rien pu contrôler. |

Une règle s'écrit :

```json
{
  "key": {"channel": 0, "id": 167838369, "extended": true},
  "edits": [
    {"signal": "BeltSpeed", "operation": "scale", "value": 1.5},
    {"byte": 3, "operation": "set", "value": 255}
  ],
  "counter": {"signal": "SequenceNo", "maximum": 0},
  "checksum": {"signal": "Crc", "algorithm": "crc8_sae_j1850", "first_byte": 0, "last_byte": 6}
}
```

`operation` vaut `set`, `add` ou `scale`. `counter` et `checksum` sont facultatifs. `maximum` à 0 désigne le maximum du signal. `prepare` crée une nouvelle trace et ne modifie jamais l'originale.

### Réponse binaire de `series`

Petit-boutiste : `id` de la commande (uint32), nombre de points `n` (uint32), `n` temps en secondes depuis la première trame (float64), puis `n` valeurs (float64). S'il y a plus de `points` valeurs, le service garde le minimum et le maximum de chaque intervalle. Une erreur arrive sous forme de réponse JSON.

## Commandes de canal

Le service les traite tout de suite, même pendant un calcul long.

| Commande | Paramètres | Résultat |
| --- | --- | --- |
| `interfaces` | aucun | `[{"name", "virtual", "up"}]` |
| `open` | `interface` | `null`. Le canal démarre en écoute seule. |
| `set_state` | `state` : `listen`, `active` ou `armed` | `null`. On passe de `listen` à `active`, puis à `armed`. |
| `load` | `trace`, `keys` : messages à rejouer | `{"replay": numéro, "frames": nombre}` |
| `start` | `replay`, `confirmed` : clés en conflit acceptées | `{"started": booléen, "conflicts": [clé]}` |
| `stop` | aucun | `null`. Le canal reste armé. |
| `emergency_stop` | aucun | `null`. Aucune trame ne part après la réponse, et le canal est désarmé. |

`start` est refusé si le canal n'est pas armé, ou s'il écoute le bus depuis moins de 5 s. Si `conflicts` n'est pas vide, rien n'a démarré. Le client demande alors confirmation, puis renvoie ces clés dans `confirmed`.

L'événement `status` contient `channel`, qui vaut `null` sans canal ouvert :

```json
{
  "interface": "vcan0", "virtual": true, "state": "armed", "replaying": true,
  "stop_reason": "none", "error": "", "replay": 1, "sent": 120, "total": 500,
  "max_late_ms": 0.08, "received": 120, "lost": 0
}
```

`stop_reason` vaut `none`, `end_of_trace`, `user`, `emergency_stop`, `link_lost`, `conflict`, `too_late` ou `bus_error`. Le canal est désarmé dans tous les cas, sauf après `end_of_trace` et la commande `stop`.
