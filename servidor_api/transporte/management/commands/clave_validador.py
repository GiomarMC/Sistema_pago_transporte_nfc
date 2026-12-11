from django.core.management.base import BaseCommand, CommandError

from transporte.models import Validador


class Command(BaseCommand):
    help = ("Muestra la clave HMAC de un validador (64 hex) para cargarla en su ESP32, "
            "o le da una nueva con --rotar. Con --mqtt, le da una contraseña MQTT nueva. "
            "Con --token, un token HTTP nuevo (sync v1) y borra el anterior")

    def add_arguments(self, parser):
        parser.add_argument("numero", type=int, help="n.º de validador")
        parser.add_argument("--rotar", action="store_true",
                            help="genera una clave nueva; la anterior deja de valer al momento")
        parser.add_argument("--mqtt", action="store_true",
                            help="genera su contraseña MQTT (se muestra solo esta vez)")
        parser.add_argument("--token", action="store_true",
                            help="genera su token HTTP (sync v1); el anterior deja de valer al momento")

    def handle(self, numero, rotar, mqtt, token, **_):
        try:
            validador = Validador.objects.get(numero=numero)
        except Validador.DoesNotExist:
            raise CommandError(f"no existe el validador {numero} "
                               "(se registra con manage.py crear_validador)") from None
        if sum([rotar, mqtt, token]) > 1:
            raise CommandError("--rotar, --mqtt y --token van por separado")
        if token:
            nuevo = validador.rotar_token()
            self.stderr.write(
                f"Token HTTP del validador {numero} renovado. El anterior (por ejemplo, el de una "
                "microSD robada) deja de valer desde ahora: cárgalo en el validador con "
                "puente_nfc.py --configurar.")
            self.stdout.write(nuevo)
            return
        if mqtt:
            clave = validador.nueva_clave_mqtt()
            self.stderr.write(
                f"Contraseña MQTT del validador {numero} (usuario \"{numero}\"). Solo se "
                "guarda su hash: anótala ahora y cárgala en su ESP32. Empieza a valer al "
                "regenerar las credenciales de Mosquitto (mosquitto/credenciales.sh).")
            self.stdout.write(clave)
            return
        if rotar:
            validador.rotar_clave_hmac()
            self.stderr.write(
                f"Clave del validador {numero} rotada. Sus paquetes con la clave anterior "
                "se rechazan desde ahora: carga la nueva en su ESP32.")
        self.stdout.write(validador.clave_hmac)
