"""Una credencial de validador robada no debe crear saldo ni cobros absurdos, y debe poder revocarse."""

from datetime import timedelta
from io import StringIO

from django.core.management import call_command
from django.core.management.base import CommandError
from django.utils import timezone
from rest_framework.authtoken.models import Token
from rest_framework.test import APIClient

from transporte import servicios
from transporte.models import Alerta, Movimiento, Tarifa, Validador
from transporte.sync_v2 import mqtt, servicio
from transporte.tests import test_api, test_sync_v2_servicio as v2


def alertas(tipo):
    return Alerta.objects.filter(tipo=tipo)


class MontoEnSyncV1(test_api.Base):
    def setUp(self):
        super().setUp()
        self.tarjeta = self.emitir()
        self.cuenta = self.tarjeta.cuenta

    def subir(self, monto, id_evento=1):
        ev = self.viaje(self.tarjeta, id_evento, operacion=id_evento, contador=10 + id_evento)
        ev["monto"] = monto
        return self.sync(101, [ev])

    def test_monto_negativo_no_abona_y_se_confirma(self):
        r = self.subir(-500)
        self.cuenta.refresh_from_db()
        self.assertEqual(self.cuenta.saldo, 1000)
        self.assertEqual(r["aceptados"], [1], "se confirma para no atascar la cola del validador")
        self.assertFalse(Movimiento.objects.filter(tipo="viaje").exists())
        self.assertEqual(alertas("evento inválido").count(), 1)

    def test_monto_cero_no_registra_nada(self):
        r = self.subir(0)
        self.cuenta.refresh_from_db()
        self.assertEqual(self.cuenta.saldo, 1000)
        self.assertEqual(r["aceptados"], [1])
        self.assertEqual(alertas("evento inválido").count(), 1)

    def test_monto_ausente_deja_alerta_de_monto(self):
        ev = self.viaje(self.tarjeta, 1, operacion=1, contador=11)
        del ev["monto"]
        self.assertEqual(self.sync(101, [ev])["aceptados"], [1])
        self.cuenta.refresh_from_db()
        self.assertEqual(self.cuenta.saldo, 1000)
        self.assertEqual(alertas("monto inválido").count(), 1)

    def test_reenvio_del_evento_malo_no_duplica_la_alerta(self):
        self.subir(-500)
        self.subir(-500)
        self.assertEqual(alertas("evento inválido").count(), 1)

    def test_el_servicio_rechaza_monto_no_positivo_aunque_no_pase_por_el_serializador(self):
        for i, monto in enumerate((-80, 0, None), start=1):
            ev = {**self.viaje(self.tarjeta, i, operacion=i, contador=20 + i),
                  "fecha": timezone.now().isoformat(), "monto": monto}
            servicios.procesar_evento(101, ev)
        self.cuenta.refresh_from_db()
        self.assertEqual(self.cuenta.saldo, 1000)
        self.assertEqual(alertas("monto inválido").count(), 3)

    def test_cobro_normal_sigue_funcionando(self):
        self.subir(80)
        self.cuenta.refresh_from_db()
        self.assertEqual(self.cuenta.saldo, 920)
        self.assertFalse(alertas("monto inválido").exists())
        self.assertFalse(alertas("monto distinto de la tarifa").exists())


class MontoDistintoDeLaTarifa(test_api.Base):
    def setUp(self):
        super().setUp()
        self.tarjeta = self.emitir()  # tarifa 2 (estudiante, 80)
        self.cuenta = self.tarjeta.cuenta
        self.assertEqual(self.cuenta.tarifa.precio, 80)

    def viaje_de(self, monto, id_evento, fecha=None):
        ev = self.viaje(self.tarjeta, id_evento, operacion=id_evento, contador=30 + id_evento,
                        fecha=fecha)
        ev["monto"] = monto
        return self.sync(101, [ev])

    def envejecer_tarifas(self, dias=30):
        Tarifa.objects.update(modificada=timezone.now() - timedelta(days=dias))

    def test_monto_mayor_que_toda_tarifa_se_cobra_y_alerta(self):
        maximo = max(Tarifa.objects.values_list("precio", flat=True))
        self.viaje_de(maximo + 1, 1)
        self.cuenta.refresh_from_db()
        self.assertEqual(self.cuenta.saldo, 1000 - (maximo + 1), "el pasajero ya viajó: se registra")
        self.assertEqual(Movimiento.objects.filter(tipo="viaje").count(), 1)
        self.assertEqual(alertas("monto distinto de la tarifa").count(), 1)

    def test_monto_distinto_con_tarifa_estable_alerta(self):
        self.envejecer_tarifas()
        self.viaje_de(130, 1)  # el precio de la tarifa general, pero la cuenta es estudiante
        self.cuenta.refresh_from_db()
        self.assertEqual(self.cuenta.saldo, 870)
        self.assertEqual(alertas("monto distinto de la tarifa").count(), 1)

    def test_monto_igual_al_precio_no_alerta(self):
        self.envejecer_tarifas()
        self.viaje_de(80, 1)
        self.assertFalse(alertas("monto distinto de la tarifa").exists())

    def test_tarifa_cambiada_hace_poco_tolera_el_precio_anterior(self):
        # Tarifa modificada hoy: un validador sin conexión cobra con la tabla vieja
        Tarifa.objects.filter(codigo=2).update(precio=90, modificada=timezone.now())
        self.viaje_de(80, 1)
        self.assertFalse(alertas("monto distinto de la tarifa").exists())

    def test_viaje_anterior_al_cambio_de_tarifa_no_alerta(self):
        Tarifa.objects.filter(codigo=2).update(precio=90, modificada=timezone.now())
        self.viaje_de(80, 1, fecha=timezone.now() - timedelta(days=10))
        self.assertFalse(alertas("monto distinto de la tarifa").exists())


class MontoEnSyncV2(v2.Base):
    def subir(self, monto, id_evento=1):
        return self.acuse(servicio.procesar(self.eventos(self.viaje(id_evento, monto=monto)), "http"))

    def test_monto_cero_no_toca_el_saldo_y_alerta(self):
        self.assertEqual(self.subir(0), 1, "se confirma para no atascar la cola")
        self.cuenta.refresh_from_db()
        self.assertEqual(self.cuenta.saldo, 1000)
        self.assertFalse(self.viajes().exists())
        self.assertEqual(alertas("monto inválido").count(), 1)

    def test_ningun_signo_abona_saldo(self):
        # El firmware manda el precio en positivo y el vector de C1 en negativo: ambos cobran
        for i, monto in enumerate((-80, 80), start=1):
            self.subir(monto, i)
        self.cuenta.refresh_from_db()
        self.assertEqual(self.cuenta.saldo, 1000 - 160)

    def test_monto_enorme_se_cobra_y_alerta(self):
        maximo = max(Tarifa.objects.values_list("precio", flat=True))
        self.subir(-(maximo + 500))
        self.cuenta.refresh_from_db()
        self.assertEqual(self.cuenta.saldo, 1000 - (maximo + 500))
        self.assertEqual(alertas("monto distinto de la tarifa").count(), 1)


class ValidadorDesactivado(test_api.Base):
    def test_sin_token_valido_no_entra_por_http(self):
        Validador.objects.filter(numero=101).update(activo=False)
        r = self.bus[101].post("/api/sync/", {"eventos": []}, format="json")
        self.assertEqual(r.status_code, 403)

    def test_sale_del_archivo_de_contrasenas_de_mosquitto(self):
        for n in (101, 102):
            Validador.objects.get(numero=n).nueva_clave_mqtt()
        usuarios = lambda: {l.split(":")[0] for l in mqtt.archivo_contrasenas("puente-clave").splitlines()}
        self.assertEqual(usuarios(), {"puente", "101", "102"})
        Validador.objects.filter(numero=101).update(activo=False)
        self.assertEqual(usuarios(), {"puente", "102"})

    def test_el_comando_del_archivo_tambien_lo_omite(self):
        Validador.objects.get(numero=101).nueva_clave_mqtt()
        Validador.objects.filter(numero=101).update(activo=False)
        salida = StringIO()
        with self.settings(MQTT_PUENTE_CLAVE="x"):
            call_command("mqtt_credenciales", stdout=salida)
        self.assertNotIn("101:", salida.getvalue())


class RotarToken(test_api.Base):
    def comando(self, *args):
        salida = StringIO()
        call_command("clave_validador", *args, stdout=salida, stderr=StringIO())
        return salida.getvalue().strip()

    def test_el_token_viejo_deja_de_valer_y_el_nuevo_funciona(self):
        viejo = Token.objects.get(user__username="validador-101").key
        nuevo = self.comando("101", "--token")
        self.assertNotEqual(nuevo, viejo)
        self.assertEqual(Token.objects.filter(user__username="validador-101").count(), 1)

        c = APIClient()
        c.credentials(HTTP_AUTHORIZATION=f"Token {viejo}")
        self.assertEqual(c.post("/api/sync/", {"eventos": []}, format="json").status_code, 401)
        c.credentials(HTTP_AUTHORIZATION=f"Token {nuevo}")
        self.assertEqual(c.post("/api/sync/", {"eventos": []}, format="json").status_code, 200)

    def test_no_toca_el_token_de_otros_validadores(self):
        otro = Token.objects.get(user__username="validador-102").key
        self.comando("101", "--token")
        self.assertEqual(self.bus[102].post("/api/sync/", {"eventos": []}, format="json").status_code, 200)
        self.assertEqual(Token.objects.get(user__username="validador-102").key, otro)

    def test_crea_el_token_si_no_tenia(self):
        Token.objects.filter(user__username="validador-101").delete()
        self.assertTrue(self.comando("101", "--token"))

    def test_no_se_mezcla_con_otras_opciones(self):
        with self.assertRaises(CommandError):
            self.comando("101", "--token", "--mqtt")
