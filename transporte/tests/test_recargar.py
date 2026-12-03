"""recargar_tarjeta() con una NTAG215 en memoria (la TarjetaVirtual del simulador).

    cd transporte && python3 -m unittest tests.test_recargar
"""

import unittest
from unittest import mock

import recargar
from simular_tarjetas import emitir
from tarjeta import claves, formato
from tarjeta.base import ErrorTarjeta
from tarjeta.ntag215 import Tarjeta215


def tarjeta(tv, **opciones):
    """La NTAG215 virtual vista como TarjetaFisica (contrato C3, #198), igual que en los programas."""
    return Tarjeta215(NtagVirtual(tv, **opciones), claves.contrasena)


class NtagVirtual:
    """Lo que recargar_tarjeta() usa de NTAG215, sobre una TarjetaVirtual."""

    def __init__(self, tv, retirada=False):
        self.tv, self.uid = tv, tv.uid
        self.retirada = retirada  # al reactivarla ya no está: se retiró de verdad
        self.reactivaciones = 0

    def reactivar(self):
        if self.retirada:
            raise ErrorTarjeta("la tarjeta se retiró del lector")
        self.reactivaciones += 1
        self.tv.autenticada = False

    def autenticar(self, pwd):
        return self.tv.comando(bytes([0x1B]) + pwd)

    def leer(self, desde, hasta):
        return self.tv.comando(bytes([0x3A, desde, hasta]))

    def contador_nfc(self):
        return int.from_bytes(self.tv.comando(b"\x39\x02"), "little")

    def escribir_paginas(self, desde, datos):
        for i in range(0, len(datos), 4):
            self.tv.escribir(desde + i // 4, datos[i:i + 4])


def servidor_falso(tv, abono=500, pierde_autenticacion=True, repetida=False, sin_respuesta=False):
    """Responde como el servidor. Mientras se espera su respuesta, el ACR122U (o pcscd) vuelve a
    seleccionar la tarjeta y se pierde la autenticación: medido el 24 nov, pasa a los 2 s sin hablarle."""
    llamadas = []

    def llamar(metodo, ruta, datos=None, **_):
        llamadas.append((metodo, ruta, datos))
        if ruta == "/api/recargas/":
            if sin_respuesta:
                raise recargar.SinConexion("timed out")
            if pierde_autenticacion:
                tv.autenticada = False
            return {"abono": abono, "hasta_seq": 7, "recarga": {"id": 31}, "repetida": repetida,
                    "cuenta": {"nombre": "Prueba", "saldo": 1500}}
        return {}

    return llamar, llamadas


class RecargarTarjeta(unittest.TestCase):
    def saldo(self, tv):
        uid = tv.uid
        est = formato.decodificar(bytes(tv.paginas[formato.PAG_INICIO * 4:(formato.PAG_FIN + 1) * 4]), uid,
                                  recargar.claves.clave_firma(uid))
        return est.registro.saldo, est.registro.recarga

    def test_graba_aunque_se_pierda_la_autenticacion_esperando_al_servidor(self):
        tv = emitir(900000101, 0, 0)
        llamar, llamadas = servidor_falso(tv)
        with mock.patch.object(recargar.api_cliente, "llamar", llamar):
            antes, despues, abono, _ = recargar.recargar_tarjeta(tarjeta(tv), 500)
        self.assertEqual((antes, despues, abono), (0, 500, 500))
        self.assertEqual(self.saldo(tv), (500, 7))
        self.assertEqual([r for _, r, _ in llamadas], ["/api/recargas/", "/api/recargas/entregas/"])

    def test_sin_perder_la_autenticacion_tambien_graba(self):
        tv = emitir(900000102, 0, 200)
        llamar, _ = servidor_falso(tv, abono=300, pierde_autenticacion=False)
        with mock.patch.object(recargar.api_cliente, "llamar", llamar):
            recargar.recargar_tarjeta(tarjeta(tv), 300)
        self.assertEqual(self.saldo(tv), (500, 7))

    def test_si_se_retira_de_verdad_la_recarga_queda_pendiente(self):
        tv = emitir(900000103, 0, 0)
        tv.cortar_escritura_tras = 1
        llamar, llamadas = servidor_falso(tv)
        with mock.patch.object(recargar.api_cliente, "llamar", llamar):
            with self.assertRaises(recargar.ErrorRecarga) as e:
                recargar.recargar_tarjeta(tarjeta(tv, retirada=True), 500)
        self.assertIn("se retiró", str(e.exception))
        self.assertIn("--aplicar", str(e.exception))
        self.assertNotIn("recargar.py --monto", str(e.exception))
        self.assertIs(e.exception.abonada, True)
        self.assertEqual([r for _, r, _ in llamadas], ["/api/recargas/"])  # sin entrega confirmada

    # --- #271 ---------------------------------------------------------------------------------

    def test_un_fallo_de_escritura_con_la_tarjeta_puesta_se_reintenta_y_graba(self):
        tv = emitir(900000104, 0, 0)
        tv.cortar_escritura_tras = 1  # falla una vez, pero la tarjeta sigue en el lector
        llamar, llamadas = servidor_falso(tv)
        t = tarjeta(tv)
        with mock.patch.object(recargar.api_cliente, "llamar", llamar):
            antes, despues, _, _ = recargar.recargar_tarjeta(t, 500)
        self.assertEqual((antes, despues), (0, 500))
        self.assertEqual(self.saldo(tv), (500, 7))
        self.assertEqual(t.chip.reactivaciones, 1)
        self.assertEqual([r for _, r, _ in llamadas], ["/api/recargas/", "/api/recargas/entregas/"])

    def test_si_falla_dos_veces_con_la_tarjeta_puesta_da_la_causa_real(self):
        tv = emitir(900000105, 0, 0)
        llamar, _ = servidor_falso(tv)
        t = tarjeta(tv)
        with mock.patch.object(recargar.api_cliente, "llamar", llamar), \
                mock.patch.object(t, "escribir_registro", side_effect=ErrorTarjeta("verificación de escritura")):
            with self.assertRaises(recargar.ErrorRecarga) as e:
                recargar.recargar_tarjeta(t, 500)
        self.assertNotIn("se retiró", str(e.exception))
        self.assertIn("verificación de escritura", str(e.exception))
        self.assertIn("--aplicar", str(e.exception))
        self.assertIs(e.exception.abonada, True)

    def test_la_clave_se_repite_mientras_la_tarjeta_no_cambia(self):
        tv = emitir(900000106, 0, 0)
        tv.cortar_escritura_tras = 1
        llamar, llamadas = servidor_falso(tv)
        with mock.patch.object(recargar.api_cliente, "llamar", llamar):
            with self.assertRaises(recargar.ErrorRecarga):
                recargar.recargar_tarjeta(tarjeta(tv, retirada=True), 500)   # no se grabó
            recargar.recargar_tarjeta(tarjeta(tv), 500)                      # reintento: misma clave
            recargar.recargar_tarjeta(tarjeta(tv), 500)                      # ya grabada: otra clave
            recargar.recargar_tarjeta(tarjeta(tv), 0)                        # --aplicar: sin clave
        claves_enviadas = [d.get("clave") for _, r, d in llamadas if r == "/api/recargas/"]
        self.assertEqual(claves_enviadas[0], claves_enviadas[1])
        self.assertRegex(claves_enviadas[0], r"^[0-9a-f]{32}$")
        self.assertNotEqual(claves_enviadas[1], claves_enviadas[2])
        self.assertIsNone(claves_enviadas[3])
        # Otro monto con la tarjeta igual es otra recarga
        self.assertNotEqual(recargar.clave_recarga(tv.uid, mock.Mock(operacion=1, recarga=0), 500),
                            recargar.clave_recarga(tv.uid, mock.Mock(operacion=1, recarga=0), 1000))

    def test_si_el_servidor_no_responde_no_se_sabe_si_se_abono(self):
        tv = emitir(900000107, 0, 0)
        llamar, _ = servidor_falso(tv, sin_respuesta=True)
        with mock.patch.object(recargar.api_cliente, "llamar", llamar):
            with self.assertRaises(recargar.ErrorRecarga) as e:
                recargar.recargar_tarjeta(tarjeta(tv), 500)
        self.assertIsNone(e.exception.abonada)
        self.assertEqual(self.saldo(tv), (0, 0))

    def test_avisa_si_el_servidor_la_tenia_registrada(self):
        tv = emitir(900000108, 0, 0)
        llamar, _ = servidor_falso(tv, repetida=True)
        with mock.patch.object(recargar.api_cliente, "llamar", llamar), \
                mock.patch("builtins.print") as impreso:
            recargar.recargar_tarjeta(tarjeta(tv), 500)
        self.assertTrue(any("ya estaba registrada" in str(c) for c in impreso.call_args_list))
        self.assertEqual(self.saldo(tv), (500, 7))


if __name__ == "__main__":
    unittest.main()
