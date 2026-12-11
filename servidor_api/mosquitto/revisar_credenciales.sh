#!/bin/bash
# Comprobación barata (sin Django) para el cron: saca de Postgres una huella de lo
# que determina el password_file de Mosquitto (cada validador con su "activo" y su
# hash MQTT) y solo si cambió desde la última vez llama a credenciales.sh.
# Así un validador desactivado en el admin pierde el acceso al broker en minutos,
# sin arrancar manage.py cada 5 minutos (la VM tiene 1/8 de OCPU).
#
#   bash mosquitto/revisar_credenciales.sh
#
# La huella vive en ~/.subepe_mqtt_huella (HUELLA_MQTT para cambiarla). Si la
# consulta falla (db caída) no hace nada y sale con error. El usuario puente
# (MQTT_PUENTE_CLAVE del .env) no entra en la huella: solo cambia con un
# despliegue, que ya corre credenciales.sh.
set -euo pipefail
cd "$(dirname "$0")/.."
compose=${COMPOSE:-docker compose}
archivo=${HUELLA_MQTT:-$HOME/.subepe_mqtt_huella}

huella=$($compose exec -T db sh -c 'psql -U "$POSTGRES_USER" -d "$POSTGRES_DB" -Atc \
  "SELECT md5(coalesce(string_agg(numero || chr(58) || activo::text || chr(58) || mqtt_clave, chr(10) ORDER BY numero), \$\$\$\$)) FROM transporte_validador"') || {
  echo "$(date -u +%FT%TZ) no se pudo consultar la base de datos; no se toca nada" >&2
  exit 1
}
if [ -z "$huella" ]; then
  echo "$(date -u +%FT%TZ) consulta sin resultado; no se toca nada" >&2
  exit 1
fi
if [ -f "$archivo" ] && [ "$(cat "$archivo")" = "$huella" ]; then
  exit 0
fi
echo "$(date -u +%FT%TZ) cambió algo en los validadores: regenerando credenciales"
COMPOSE="$compose" bash mosquitto/credenciales.sh
echo "$huella" > "$archivo"
