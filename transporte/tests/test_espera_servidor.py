"""
Espera al servidor en la emisión (#264): la micro de producción a veces tarda más de 5 s.

Se usa un servidor HTTP falso de verdad (hilo con http.server) que imita las rutas de la
emisión, y la tarjeta NTAG215 virtual. Ningún test toca el api.json del usuario.
"""

import json
import tempfile
import threading
import time
import unittest
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from unittest.mock import patch

import api_cliente
import emitir_tarjeta
from tests.apoyo215 import EntornoTarjetas, UID_PRUEBA, con_tarjeta

UID = UID_PRUEBA.hex().upper()


class Estado:
    """Lo que hay en el servidor falso y cómo se porta."""

    def __init__(self):
        self.tarjetas = {}      # id -> {"id", "uid", "estado", "cuenta"}
        self.cuentas = {2: {"id": 2, "nombre": "Luis", "documento": "5", "tarifa_nombre": "general"}}
        self.nuevas = set()     # cuentas creadas por una reserva
        self.siguiente = 1
        self.retraso_reserva = 0    # segundos que tarda en responder (tras crear)
        self.retraso_confirmar = 0  # ídem, tras aplicar
        self.cortar_tras_reserva = False
        self.cortado = False
        self.perder_reserva = False

    def pendientes(self):
        return [t for t in self.tarjetas.values() if t["estado"] == "pendiente"]

    def cuenta_con_tarjetas(self, cuenta):
        tarjetas = [{k: t[k] for k in ("id", "uid", "estado")}
                    for t in self.tarjetas.values() if t["cuenta"] == cuenta["id"]]
        return {**cuenta, "tarjetas": tarjetas, "movimientos": []}


class Manejador(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def responder(self, estado, cuerpo=None):
        datos = b"" if cuerpo is None else json.dumps(cuerpo).encode()
        try:
            self.send_response(estado)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(datos)))
            self.end_headers()
            self.wfile.write(datos)
        except OSError:  # el cliente ya se cansó de esperar
            pass

    def do_GET(self):
        self.atender("GET")

    def do_POST(self):
        self.atender("POST")

    def atender(self, metodo):
        est = self.server.estado
        largo = int(self.headers.get("Content-Length") or 0)
        datos = json.loads(self.rfile.read(largo)) if largo else {}
        if est.cortado:  # sin red: se corta la conexión sin responder
            self.close_connection = True
            return
        url = urllib.parse.urlparse(self.path)
        ruta = url.path
        partes = ruta.strip("/").split("/")  # api, emisiones, <id>, accion
        if metodo == "POST" and ruta == "/api/emisiones/":
            return self.reservar(est, datos)
        if metodo == "POST" and partes[:2] == ["api", "emisiones"] and len(partes) == 4:
            return self.accion(est, int(partes[2]), partes[3], datos)
        if metodo == "GET" and ruta == "/api/cuentas/":
            documento = urllib.parse.parse_qs(url.query).get("documento", [""])[0]
            for cuenta in est.cuentas.values():
                if cuenta["documento"] == documento:
                    return self.responder(200, est.cuenta_con_tarjetas(cuenta))
            return self.responder(404, {"detail": "No encontrado."})
        if metodo == "GET" and partes[:2] == ["api", "cuentas"]:
            cuenta = est.cuentas.get(int(partes[2]))
            if cuenta:
                return self.responder(200, est.cuenta_con_tarjetas(cuenta))
            return self.responder(404, {"detail": "No encontrado."})
        if metodo == "GET" and partes[:2] == ["api", "tarjetas"]:
            tarjeta = est.tarjetas.get(int(partes[2]))
            if tarjeta:
                return self.responder(200, {"id": tarjeta["id"], "uid": tarjeta["uid"],
                                            "estado": tarjeta["estado"]})
        self.responder(404, {"detail": "No encontrado."})

    def reservar(self, est, datos):
        if est.perder_reserva:  # la petición no llega: no se crea nada
            self.close_connection = True
            return
        if "cuenta" in datos:
            cuenta = est.cuentas.get(datos["cuenta"])
            if cuenta is None:
                return self.responder(404, {"error": "no existe la cuenta"})
        else:
            cuenta = {"id": 10 + est.siguiente, "nombre": datos["nombre"],
                      "documento": datos["documento"], "tarifa_nombre": "general"}
            est.cuentas[cuenta["id"]] = cuenta
            est.nuevas.add(cuenta["id"])
        tarjeta = {"id": est.siguiente, "uid": datos["uid"], "estado": "pendiente",
                   "cuenta": cuenta["id"]}
        est.tarjetas[tarjeta["id"]] = tarjeta
        est.siguiente += 1
        if est.cortar_tras_reserva:
            est.cortado = True
        time.sleep(est.retraso_reserva)
        self.responder(201, {"tarjeta": tarjeta["id"], "cuenta": cuenta, "tarifa": 1,
                             "saldo": 1000, "recarga_inicial": 0})

    def accion(self, est, id_tarjeta, accion, datos):
        tarjeta = est.tarjetas.get(id_tarjeta)
        if tarjeta is None or tarjeta["estado"] != "pendiente":
            return self.responder(409, {"error": "la tarjeta no está pendiente"})
        if accion == "confirmar":
            tarjeta["estado"] = "activa"
            time.sleep(est.retraso_confirmar)
            return self.responder(200, {"bloqueadas": []})
        del est.tarjetas[id_tarjeta]
        if tarjeta["cuenta"] in est.nuevas:  # como el servidor: la cuenta de la reserva se borra
            del est.cuentas[tarjeta["cuenta"]]
        self.responder(204)


class EsperaServidor(EntornoTarjetas):
    def setUp(self):
        super().setUp()
        self.est = Estado()
        servidor = ThreadingHTTPServer(("127.0.0.1", 0), Manejador)
        servidor.estado = self.est
        servidor.daemon_threads = True
        threading.Thread(target=servidor.serve_forever, daemon=True).start()
        self.addCleanup(servidor.server_close)
        self.addCleanup(servidor.shutdown)
        directorio = tempfile.TemporaryDirectory()
        self.addCleanup(directorio.cleanup)
        conf = Path(directorio.name) / "api.json"
        conf.write_text(json.dumps({"url": f"http://127.0.0.1:{servidor.server_port}",
                                    "token_operador": "t"}))
        ruta = patch.object(api_cliente, "RUTA_CONF", conf)
        ruta.start()
        self.addCleanup(ruta.stop)

    def emitir(self, *extra, espera=None):
        """Emite en una tarjeta virtual de fábrica; devuelve (salida, código)."""
        conexion = self.tarjeta_de_fabrica()
        cliente_nuevo = ("--nombre", "Ana", "--dni", "1", "--tarifa", "general")
        argumentos = extra or cliente_nuevo
        parche = patch.object(api_cliente, "ESPERA", espera or api_cliente.ESPERA)
        with con_tarjeta(emitir_tarjeta, conexion), parche:
            return self.ejecutar(emitir_tarjeta.main, *argumentos, "--sin-comprobante")

    def test_espera_por_omision_de_30_s(self):
        self.assertEqual(api_cliente.ESPERA, 30)
        for funcion in (api_cliente.llamar, api_cliente.llamar_html):
            with patch("urllib.request.urlopen", side_effect=OSError("x")) as abrir:
                with self.assertRaises(api_cliente.SinConexion):
                    funcion("GET", "/api/x/")
            self.assertEqual(abrir.call_args.kwargs["timeout"], 30)

    # --- Criterio 1: el servidor tarda más de 5 s ------------------------------------

    def test_reserva_que_tarda_mas_de_5_s_termina_bien(self):
        self.est.retraso_reserva = 5.5
        salida, codigo = self.emitir()
        self.assertIsNone(codigo, salida)
        self.assertIn("[OK] Tarjeta emitida y verificada", salida)
        self.assertEqual(self.est.pendientes(), [])
        self.assertEqual([t["estado"] for t in self.est.tarjetas.values()], ["activa"])

    # --- Criterio 2: reserva creada cuya respuesta no llega --------------------------

    def comprobar_cancelada(self, salida, codigo):
        self.assertIsNotNone(codigo)
        self.assertEqual(self.est.pendientes(), [], salida)
        self.assertIn("cancelada la tarjeta pendiente n.º 1", salida)
        self.assertIn(UID, salida)

    def test_reserva_sin_respuesta_cliente_nuevo_se_cancela(self):
        self.est.retraso_reserva = 1.5
        salida, codigo = self.emitir(espera=0.5)
        self.comprobar_cancelada(salida, codigo)
        self.assertNotIn(11, self.est.cuentas)  # la cuenta nueva tampoco queda

    def test_reserva_sin_respuesta_con_cuenta_se_cancela(self):
        self.est.retraso_reserva = 1.5
        salida, codigo = self.emitir("--cuenta", "2", espera=0.5)
        self.comprobar_cancelada(salida, codigo)

    def test_reserva_que_no_llego_dice_que_no_quedo_nada(self):
        self.est.perder_reserva = True
        salida, codigo = self.emitir(espera=0.5)
        self.assertIsNotNone(codigo)
        self.assertIn(f"en el servidor no quedó ninguna tarjeta pendiente con UID {UID}", salida)

    def test_rechazo_4xx_de_la_reserva_no_limpia_nada(self):
        salida, codigo = self.emitir("--cuenta", "99")
        self.assertIn("[X] No se emitió la tarjeta", str(codigo))
        self.assertNotIn("[!]", salida)

    def test_recuperacion_sin_red_avisa_con_uid_y_pasos(self):
        self.est.retraso_reserva = 1.5
        self.est.cortar_tras_reserva = True
        salida, codigo = self.emitir(espera=0.5)
        self.assertIsNotNone(codigo)
        self.assertEqual(len(self.est.pendientes()), 1)  # no se pudo limpiar...
        self.assertIn("no se pudo comprobar el servidor", salida)  # ...pero se avisó
        self.assertIn(f"UID {UID}", salida)
        self.assertIn("el DNI 1", salida)
        self.assertIn("POST /api/emisiones/<id>/cancelar/", salida)

    # --- Confirmación sin respuesta --------------------------------------------------

    def test_confirmacion_aplicada_pero_sin_respuesta_termina_bien(self):
        self.est.retraso_confirmar = 1.5
        salida, codigo = self.emitir(espera=0.5)
        self.assertIsNone(codigo, salida)
        self.assertIn("La confirmación tardó demasiado, pero el servidor sí la aplicó", salida)
        self.assertIn("[OK] Tarjeta emitida y verificada", salida)
        self.assertEqual([t["estado"] for t in self.est.tarjetas.values()], ["activa"])


if __name__ == "__main__":
    unittest.main()
