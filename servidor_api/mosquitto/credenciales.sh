#!/bin/bash
# Regenera el password_file de Mosquitto desde la base de datos y lo recarga:
# el usuario puente (MQTT_PUENTE_CLAVE del .env) y cada validador activo con
# contraseña MQTT (manage.py clave_validador <n.º> --mqtt).
#
#   bash mosquitto/credenciales.sh
#
# Lo corre desplegar.sh en cada despliegue y revisar_credenciales.sh (cron de
# instalar_cron.sh, cada 5 minutos, solo si cambió algo: así un validador
# desactivado en el admin pierde el acceso al broker en minutos); a mano, después de dar o cambiar una contraseña MQTT. Solo maneja
# hashes: la contraseña en claro no pasa por aquí.
#
# Si un usuario desaparece del archivo (validador desactivado), se reinicia
# Mosquitto: un HUP recarga las contraseñas pero no echa a quien ya está conectado.
set -euo pipefail
cd "$(dirname "$0")/.."
compose=${COMPOSE:-docker compose}

archivo=$(mktemp)
trap 'rm -f "$archivo"' EXIT
$compose exec -T web python manage.py mqtt_credenciales > "$archivo"
if [ ! -s "$archivo" ]; then
  echo "   Mosquitto: no se pudo generar el archivo (¿web caído?); no se toca nada" >&2
  exit 1
fi
antiguos=$($compose exec -T mosquitto sh -c 'cut -d: -f1 /mosquitto/data/passwd 2>/dev/null || true')
$compose exec -T mosquitto sh -c '
  set -e
  cat > /mosquitto/data/passwd.nuevo
  chown 1883:1883 /mosquitto/data/passwd.nuevo
  chmod 600 /mosquitto/data/passwd.nuevo
  mv -f /mosquitto/data/passwd.nuevo /mosquitto/data/passwd' < "$archivo"
# ¿Se fue alguien? (comm -23: usuarios del archivo viejo que ya no están en el nuevo)
quitados=$(comm -23 <(tr -d '\r' <<<"$antiguos" | grep . | sort) <(cut -d: -f1 "$archivo" | sort) || true)
if [ -n "$quitados" ]; then
  $compose restart mosquitto >/dev/null 2>&1
  echo "   Mosquitto reiniciado para echar a: $(paste -sd' ' <<<"$quitados")"
else
  $compose kill -s HUP mosquitto >/dev/null 2>&1
fi
echo "   Mosquitto: $(grep -c . "$archivo" || true) usuarios ($(cut -d: -f1 "$archivo" | paste -sd' ' -))"
