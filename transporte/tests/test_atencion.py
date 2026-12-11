"""Programa de atención (atencion.py) sin ventana, y las funciones que comparte con la terminal:
emitir_tarjeta.emitir() y leer_tarjeta.leer(). Con la NTAG215 virtual y un servidor falso:
no se toca el lector ni la red.

    cd transporte && python3 -m unittest tests.test_atencion
"""

import queue
import tempfile
import threading
import unittest
from pathlib import Path
from unittest.mock import patch

import api_cliente
import atencion
import config
import emitir_tarjeta
import leer_tarjeta
from api_cliente import ErrorAPI
from recargar import ErrorRecarga
from tarjeta.base import ErrorTarjeta

from tests.apoyo215 import EntornoTarjetas, abrir
from tests.test_regresion_215 import RESERVA, ApiFalsa


class Entorno(unittest.TestCase):
    def setUp(self):
        super().setUp()
        directorio = tempfile.TemporaryDirectory()
        self.addCleanup(directorio.cleanup)
        self.dir = Path(directorio.name)

    def crear(self, nombre, contenido):
        ruta = self.dir / nombre
        ruta.write_bytes(contenido if isinstance(contenido, bytes) else contenido.encode())
        return ruta


class ComprobarEntorno(Entorno):
    def comprobar(self, clave, api):
        with patch.object(config, "RUTA_CLAVE_MAESTRA", clave), patch.object(api_cliente, "RUTA_CONF", api):
            return atencion.comprobar_entorno()

    def test_todo_en_orden(self):
        clave = self.crear("clave.bin", bytes(32))
        api = self.crear("api.json", '{"url": "http://x", "token_operador": "t"}')
        self.assertEqual(self.comprobar(clave, api), [])

    def test_sin_clave_maestra_no_la_crea(self):
        clave = self.dir / "clave.bin"
        api = self.crear("api.json", '{"url": "http://x", "token_operador": "t"}')
        errores = self.comprobar(clave, api)
        self.assertEqual(len(errores), 1)
        self.assertIn("Falta la clave maestra", errores[0])
        self.assertFalse(clave.exists())

    def test_clave_maestra_de_otro_tamano(self):
        clave = self.crear("clave.bin", bytes(31))
        api = self.crear("api.json", '{"url": "http://x", "token_operador": "t"}')
        self.assertIn("32 bytes", self.comprobar(clave, api)[0])

    def test_sin_api_json(self):
        errores = self.comprobar(self.crear("clave.bin", bytes(32)), self.dir / "api.json")
        self.assertEqual(len(errores), 1)
        self.assertIn("Falta", errores[0])

    def test_api_json_incompleto_o_roto(self):
        clave = self.crear("clave.bin", bytes(32))
        self.assertIn("token_operador", self.comprobar(clave, self.crear("a.json", '{"url": "x"}'))[0])
        self.assertIn("No se pudo leer", self.comprobar(clave, self.crear("b.json", "{roto"))[0])

    def test_acumula_los_problemas(self):
        self.assertEqual(len(self.comprobar(self.dir / "no.bin", self.dir / "no.json")), 2)


class Formulario(unittest.TestCase):
    def test_emision_valida(self):
        d = atencion.validar_emision("  Ana Quispe ", " 71234567 ", "estudiante", "10.5")
        self.assertEqual(d, {"nombre": "Ana Quispe", "dni": "71234567", "tarifa": "estudiante",
                             "recarga": 1050})

    def test_emision_sin_saldo(self):
        self.assertEqual(atencion.validar_emision("Ana", "1", "general", "  ")["recarga"], 0)

    def test_emision_invalida(self):
        for argumentos, texto in ((("", "1", "general", ""), "nombre"), (("Ana", " ", "general", ""), "DNI"),
                                  (("Ana", "1", "", ""), "tarifa"), (("Ana", "1", "vip", ""), "tarifa"),
                                  (("Ana", "1", "general", "abc"), "inválido")):
            with self.assertRaisesRegex(ValueError, texto):
                atencion.validar_emision(*argumentos)

    def test_busqueda(self):
        self.assertEqual(atencion.validar_busqueda("cuenta", " 12 "), ("cuenta", 12))
        self.assertEqual(atencion.validar_busqueda("dni", " 7123 "), ("dni", "7123"))
        for modo, texto in (("dni", " "), ("cuenta", "abc"), ("cuenta", "0"), ("cuenta", "-3")):
            with self.assertRaises(ValueError):
                atencion.validar_busqueda(modo, texto)

    def test_monto(self):
        self.assertEqual(atencion.validar_monto("S/ 2.50"), 250)
        for texto in ("0", "0.00", "", "dos"):
            with self.assertRaises(ValueError):
                atencion.validar_monto(texto)

    def test_consejo_de_recarga_no_sugiere_repetir_lo_que_duplica(self):
        self.assertEqual(atencion.consejo_recarga(ErrorRecarga("x", abonada=True)), "")
        self.assertIn("15 minutos", atencion.consejo_recarga(ErrorRecarga("x", abonada=None)))
        self.assertIn("No se abonó nada", atencion.consejo_recarga(ErrorRecarga("x", abonada=False)))
        self.assertIn("No se abonó nada", atencion.consejo_recarga(ErrorTarjeta("x")))


class Emision(EntornoTarjetas):
    def emitir(self, conexion, api=None, **extra):
        api = api or ApiFalsa()
        t = abrir(conexion)
        avisos = []
        try:
            with patch("api_cliente.llamar", side_effect=api):
                r = emitir_tarjeta.emitir(t, nombre="Ana", dni="1", tarifa="general",
                                          avisar=avisos.append, **extra)
        finally:
            t.cerrar()
        return r, api, avisos

    def test_emitir_devuelve_el_resultado(self):
        r, api, avisos = self.emitir(self.tarjeta_de_fabrica())
        self.assertEqual(r["uid"], "04A1B2C3D4E5F6")
        self.assertEqual(r["contador"], 1)
        self.assertEqual(r["estado"].registro.saldo, 1000)
        self.assertEqual(avisos, ["Grabando..."])
        self.assertEqual(api.rutas(), ["/api/emisiones/", "/api/emisiones/7/confirmar/"])
        lineas = emitir_tarjeta.lineas_resultado(r)
        self.assertEqual(lineas[0], "[OK] Tarjeta emitida y verificada")
        self.assertIn("  Saldo:       S/ 10.00", lineas)

    def test_tarjeta_ya_emitida_lanza_error_sin_llamar_al_servidor(self):
        conexion = self.tarjeta_de_fabrica()
        self.emitir(conexion)
        api = ApiFalsa()
        with self.assertRaises(emitir_tarjeta.ErrorEmision) as e:
            self.emitir(conexion, api)
        self.assertIn("ya está emitida", str(e.exception))
        self.assertEqual(api.llamadas, [])
        self.assertIn("Reemitir", atencion.mensaje_emision(e.exception))
        self.assertNotIn("--forzar", atencion.mensaje_emision(e.exception))

    def test_si_el_servidor_falla_tras_reservar_cancela_la_reserva(self):
        class Api(ApiFalsa):
            def __call__(self, metodo, ruta, datos=None):
                if ruta.endswith("/confirmar/"):
                    self.llamadas.append((metodo, ruta, datos))
                    raise ErrorAPI(409, "no está pendiente")
                return super().__call__(metodo, ruta, datos)
        api = Api()
        with self.assertRaises(emitir_tarjeta.ErrorEmision) as e:
            self.emitir(self.tarjeta_de_fabrica(), api)
        self.assertIn("no está pendiente", str(e.exception))
        self.assertEqual(api.llamadas[-1][1], "/api/emisiones/7/cancelar/")

    def test_leer_devuelve_datos_y_lineas(self):
        conexion = self.tarjeta_de_fabrica()
        self.emitir(conexion)
        t = abrir(conexion)
        try:
            datos = leer_tarjeta.leer(t)
        finally:
            t.cerrar()
        self.assertEqual((datos["uid"], datos["estado_texto"], datos["tarifa"]),
                         ("04A1B2C3D4E5F6", "activa", "general"))
        lineas = leer_tarjeta.lineas_tarjeta(datos)
        self.assertIn("Tarjeta n.º:  7   Cuenta: 3", lineas)
        self.assertTrue(any(l.startswith("Registro A:") and "S/ 10.00" in l and "<- vigente" in l
                            for l in lineas))
        with patch("api_cliente.llamar", side_effect=ApiFalsa()):  # no sabe /api/tarjetas/7/
            self.assertIn("Sin conexión", leer_tarjeta.lineas_servidor(datos)[0])

    def test_leer_tarjeta_de_fabrica_da_error_claro(self):
        t = abrir(self.tarjeta_de_fabrica())
        try:
            with self.assertRaises(leer_tarjeta.ErrorLectura) as e:
                leer_tarjeta.leer(t)
        finally:
            t.cerrar()
        self.assertTrue(str(e.exception).startswith("UID 04A1B2C3D4E5F6:"))


class TrabajadorTest(EntornoTarjetas):
    def setUp(self):
        super().setUp()
        self.cola = queue.Queue()
        self.conexion = self.tarjeta_de_fabrica()
        self.vacias = 2  # veces que el lector no encuentra tarjeta antes de que llegue
        self.abiertas = []
        self.t = atencion.Trabajador(self.cola, esperar=self.esperar, comprobante=self.abrir_comprobante)
        self.comprobantes = []

    def esperar(self, mensaje=None, timeout=None):
        if self.vacias:
            self.vacias -= 1
            return None
        t = abrir(self.conexion)
        self.abiertas.append(t)
        return t

    def abrir_comprobante(self, id_tarjeta, codigo):
        self.comprobantes.append((id_tarjeta, codigo))
        return True

    def correr(self, funcion, *args, api=None):
        with patch("api_cliente.llamar", side_effect=api or ApiFalsa()):
            self.t.lanzar(funcion, *args)
            self.t.hilo.join(10)
        self.assertFalse(self.t.ocupado())
        mensajes = []
        while not self.cola.empty():
            mensajes.append(self.cola.get())
        return mensajes

    def final(self, mensajes):
        return mensajes[-1]

    def test_emitir_cliente_nuevo(self):
        m = self.correr(lambda: self.t.emitir(nombre="Ana", dni="1", tarifa="general"))
        tipo, r = self.final(m)
        self.assertEqual(tipo, "fin")
        self.assertEqual(r.lineas[0], "[OK] Tarjeta emitida y verificada")
        self.assertEqual(r.limpiar, "emitir")
        self.assertFalse(r.aviso)
        self.assertIn(("critico",), m)
        self.assertEqual(m[0], ("estado", "Acerque la tarjeta al lector..."))
        self.assertEqual(len(self.abiertas), 1)

    def test_emitir_con_recarga_inicial(self):
        m = self.correr(lambda: self.t.emitir(nombre="Ana", dni="1", tarifa="general", recarga=500),
                        api=ApiFalsa(abono=500))
        r = self.final(m)[1]
        self.assertTrue(any("Recarga:     S/ 5.00 -> saldo S/ 15.00" in l for l in r.lineas), r.lineas)

    def test_recarga_inicial_fallida_avisa_sin_perder_la_emision(self):
        # el servidor no responde a /api/recargas/: no se sabe si se abonó (abonada None)
        m = self.correr(lambda: self.t.emitir(nombre="Ana", dni="1", tarifa="general", recarga=500),
                        api=self.api_sin_recargas())
        r = self.final(m)[1]
        self.assertTrue(r.aviso)
        texto = "\n".join(r.lineas)
        self.assertIn("[OK] Tarjeta emitida", texto)
        self.assertIn("la recarga inicial falló", texto)
        self.assertIn("15 minutos", texto)
        self.assertIn("pestaña Recarga", texto)

    def api_sin_recargas(self):
        base = ApiFalsa()

        def api(metodo, ruta, datos=None):
            if ruta == "/api/recargas/":
                raise api_cliente.SinConexion("sin red")
            return base(metodo, ruta, datos)
        return api

    def test_comprobante_en_hilo_aparte(self):
        class Api(ApiFalsa):
            def __call__(self, metodo, ruta, datos=None):
                if ruta.endswith("/confirmar/"):
                    return {"bloqueadas": [], "codigo_activacion": "ABC123", "codigo_expira": "mañana"}
                return super().__call__(metodo, ruta, datos)
        m = self.correr(lambda: self.t.emitir(nombre="Ana", dni="1", tarifa="general"), api=Api())
        self.assertTrue(any("ABC123" in l for l in self.final(m)[1].lineas))
        for hilo in threading.enumerate():
            if hilo is not threading.current_thread():
                hilo.join(2)
        self.assertEqual(self.comprobantes, [(7, "ABC123")])

    def test_sin_comprobante_no_lo_abre(self):
        class Api(ApiFalsa):
            def __call__(self, metodo, ruta, datos=None):
                if ruta.endswith("/confirmar/"):
                    return {"bloqueadas": [], "codigo_activacion": "ABC123", "codigo_expira": "mañana"}
                return super().__call__(metodo, ruta, datos)
        self.correr(lambda: self.t.emitir(nombre="Ana", dni="1", tarifa="general",
                                          abrir_comprobante=False), api=Api())
        self.assertEqual(self.comprobantes, [])

    def test_error_al_emitir_en_tarjeta_ya_emitida(self):
        self.correr(lambda: self.t.emitir(nombre="Ana", dni="1", tarifa="general"))
        self.vacias = 0
        m = self.correr(lambda: self.t.emitir(nombre="Ana", dni="1", tarifa="general"))
        tipo, texto = self.final(m)
        self.assertEqual(tipo, "error")
        self.assertIn("No se emitió la tarjeta: la tarjeta ya está emitida", texto)
        self.assertIn("Reemitir", texto)
        self.assertEqual(len(self.abiertas), 2)  # la tarjeta se cierra siempre

    def test_cancelar_mientras_espera(self):
        def esperar(mensaje=None, timeout=None):
            self.t.cancelar.set()
            return None
        self.t.esperar = esperar
        m = self.correr(lambda: self.t.emitir(nombre="Ana", dni="1", tarifa="general"))
        self.assertEqual(self.final(m), ("cancelado",))
        self.assertNotIn(("critico",), m)

    def test_lector_desconectado(self):
        def esperar(mensaje=None, timeout=None):
            raise ErrorTarjeta("no se encontró ningún lector (¿conectado? ¿pcscd activo?)")
        self.t.esperar = esperar
        tipo, texto = self.final(self.correr(self.t.leer))
        self.assertEqual(tipo, "error")
        self.assertIn("no se encontró ningún lector", texto)

    def test_error_inesperado_no_cuelga(self):
        def usar():
            raise KeyError("x")
        tipo, texto = self.final(self.correr(usar))
        self.assertEqual(tipo, "error")
        self.assertIn("Error inesperado", texto)

    def test_no_admite_dos_operaciones_a_la_vez(self):
        self.t.esperar = lambda mensaje=None, timeout=None: (self.t.cancelar.wait(0.2) and None)
        self.t.lanzar(self.t.leer)
        with self.assertRaises(RuntimeError):
            self.t.lanzar(self.t.leer)
        self.t.cancelar.set()
        self.t.hilo.join(5)

    def emitida(self):
        self.correr(lambda: self.t.emitir(nombre="Ana", dni="1", tarifa="general"))
        self.vacias = 0

    def test_recargar(self):
        self.emitida()

        class Api(ApiFalsa):
            def __call__(self, metodo, ruta, datos=None):
                resp = super().__call__(metodo, ruta, datos)
                if ruta == "/api/recargas/":
                    resp["cuenta"] = {**resp["cuenta"], "saldo": 1500}
                return resp
        m = self.correr(lambda: self.t.recargar(500), api=Api(abono=500))
        tipo, r = self.final(m)
        self.assertEqual(tipo, "fin", r)
        self.assertIn("  Saldo en tarjeta:   S/ 10.00 -> S/ 15.00", r.lineas)
        self.assertIn("  Saldo de la cuenta: S/ 15.00", r.lineas)
        self.assertEqual(r.limpiar, "recarga")

    def test_recargar_sin_respuesta_aconseja_repetir_sin_duplicar(self):
        self.emitida()
        tipo, texto = self.final(self.correr(lambda: self.t.recargar(500), api=self.api_sin_recargas()))
        self.assertEqual(tipo, "error")
        self.assertIn("no se sabe si registró la recarga", texto)
        self.assertIn("no se abonará otra vez", texto)

    def test_recargar_tarjeta_sin_emitir(self):
        self.vacias = 0
        tipo, texto = self.final(self.correr(lambda: self.t.recargar(500)))
        self.assertEqual(tipo, "error")
        self.assertIn("tarjeta no válida", texto)

    def test_leer(self):
        self.emitida()
        tipo, r = self.final(self.correr(self.t.leer))
        self.assertEqual(tipo, "fin")
        self.assertIn("Estado:       activa", r.lineas)
        self.assertTrue(any("Sin conexión" in l for l in r.lineas))

    def test_buscar_cuenta(self):
        cuenta = {**RESERVA["cuenta"], "saldo": 1500,
                  "tarjetas": [{"id": 7, "uid": "04AA", "estado": "activa"}]}
        llamadas = []

        def api(metodo, ruta, datos=None):
            llamadas.append(ruta)
            return cuenta
        tipo, r = self.final(self.correr(lambda: self.t.buscar_cuenta("dni", "1 2"), api=api))
        self.assertEqual(tipo, "fin")
        self.assertEqual(llamadas, ["/api/cuentas/?documento=1%202"])
        self.assertEqual(r.datos, cuenta)
        self.assertIn("Saldo:    S/ 15.00", r.lineas)
        self.assertIn("  n.º 7  UID 04AA  activa", r.lineas)

    def test_buscar_cuenta_inexistente(self):
        def api(metodo, ruta, datos=None):
            raise ErrorAPI(404, "No encontrado.")
        tipo, texto = self.final(self.correr(lambda: self.t.buscar_cuenta("cuenta", 99), api=api))
        self.assertEqual((tipo, texto), ("error", "No existe esa cuenta."))

    def test_reemplazo_emite_con_la_cuenta(self):
        api = ApiFalsa()
        self.correr(lambda: self.t.emitir(cuenta=3), api=api)
        self.assertEqual(api.llamadas[0], ("POST", "/api/emisiones/", {"uid": "04A1B2C3D4E5F6", "cuenta": 3}))


if __name__ == "__main__":
    unittest.main()
