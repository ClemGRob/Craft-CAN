#!/bin/sh
# Lance une commande dans un espace réseau isolé qui contient seulement vcan0 et vcan1.
# Aucune interface de la machine n'y est visible : un test ne peut pas émettre sur un vrai bus.
# Renvoie 77 (test ignoré) si l'espace ou vcan n'est pas disponible.
setup='ip link set lo up && ip link add vcan0 type vcan && ip link add vcan1 type vcan &&
  ip link set vcan0 mtu 72 up && ip link set vcan1 mtu 72 up'
if unshare -rn sh -c "$setup" 2>/dev/null; then
  exec unshare -rn sh -c "$setup && exec \"\$@\"" sh "$@"
elif sudo -n unshare -n sh -c "$setup" 2>/dev/null; then
  exec sudo -n unshare -n sh -c "$setup && exec \"\$@\"" sh "$@"
fi
echo "vcan indisponible : test ignoré"
exit 77
