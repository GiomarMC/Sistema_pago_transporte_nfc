#!/bin/bash
# Instala en el crontab del usuario dos tareas:
#  - la verificación diaria del libro mayor (verificar_libro.sh) a las 03:30 de Perú,
#    después del respaldo de las 03:00;
#  - cada 5 minutos, mosquitto/revisar_credenciales.sh: una consulta psql barata (sin
#    Django) con la huella de los validadores; solo si cambió regenera las contraseñas
#    MQTT (credenciales.sh), para que un validador desactivado en el admin deje de
#    entrar al broker sin esperar al próximo despliegue.
#
# Perú es UTC-5 sin horario de verano; la VM está en UTC y el cron de Ubuntu no
# entiende CRON_TZ: por eso 08:30. Solo toca sus propias líneas (la marca del
# final); si ya están, no hace nada. desplegar.sh lo llama en cada despliegue.
# A mano, en la VM:  bash instalar_cron.sh
set -euo pipefail
cd "$(dirname "$0")"

# instalar "<marca>" "<línea sin marca>" "<mensaje>"
instalar() {
  local marca=$1 linea="$2 $1" actual
  actual=$(crontab -l 2>/dev/null || true)
  if grep -qxF "$linea" <<<"$actual"; then
    return 0
  fi
  { grep -vF "$marca" <<<"$actual" | grep -v '^$' || true; echo "$linea"; } | crontab -
  echo "== Cron: $3"
}

instalar "# subepe: verificar_libro" \
  "30 8 * * * bash $PWD/verificar_libro.sh >> $HOME/verificar_libro.log 2>&1" \
  "verificar_libro a las 03:30 de Perú (log en ~/verificar_libro.log)"
instalar "# subepe: credenciales_mqtt" \
  "*/5 * * * * COMPOSE=\"docker compose -f docker-compose.yml -f docker-compose.prod.yml\" bash $PWD/mosquitto/revisar_credenciales.sh >> $HOME/credenciales_mqtt.log 2>&1" \
  "credenciales_mqtt cada 5 minutos (log en ~/credenciales_mqtt.log)"
