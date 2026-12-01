"""Trazas APDU de la NTAG 424 DNA (M1-07, #41): el JSON de contrato coincide con el generador y el controlador
Python lo reproduce byte a byte con un lector falso."""

import json
import unittest
from pathlib import Path

import generar_vectores_424 as g
from tarjeta import apdu424 as a
from tarjeta import ev2

H = bytes.fromhex
VECTORES = Path(__file__).resolve().parents[2] / "docs" / "contratos" / "vectores_424.json"


class LectorFalso:
    """Compara cada APDU con la grabada y devuelve la respuesta grabada (null = tarjeta retirada)."""

    def __init__(self, traza):
        self.traza, self.n = traza, 0

    def transmitir(self, apdu: bytes) -> bytes:
        assert self.n < len(self.traza), f"APDU de más: {apdu.hex()}"
        esperado = self.traza[self.n]
        self.n += 1
        assert apdu.hex() == esperado["apdu"], f"APDU {self.n - 1}: {apdu.hex()} != {esperado['apdu']}"
        if esperado["respuesta"] is None:
            raise a.TarjetaRetirada("sin respuesta")
        return H(esperado["respuesta"])


class VectoresTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.v = json.loads(VECTORES.read_text(encoding="utf-8"))

    def test_el_generador_reproduce_el_archivo(self):
        self.assertEqual(g.texto(), VECTORES.read_text(encoding="utf-8"))

    def test_cada_escenario_se_reproduce_con_una_traza_grabada(self):
        for e in self.v["escenarios"]:
            with self.subTest(e["nombre"]):
                lector = LectorFalso(e["traza"])
                pasos = g.ejecutar(H(e["uid"]), H(e["k1"]), H(e["k2"]), g.rng_fijo([H(r) for r in e["rnd_a"]]),
                                   e["pasos"], lector.transmitir)
                self.assertEqual(pasos, e["pasos"])
                self.assertEqual(lector.n, len(e["traza"]))  # el controlador no se dejó APDU sin enviar

    def test_nombres_de_error_y_cobertura(self):
        usados = {p["error"] for e in self.v["escenarios"] for p in e["pasos"] if "error" in p}
        self.assertLessEqual(usados, set(g.ERRORES))
        self.assertEqual(usados, set(g.ERRORES))
        for e in self.v["escenarios"]:
            for p in e["pasos"]:
                self.assertEqual("sw" in p, p.get("error") == "COMANDO_RECHAZADO", e["nombre"])

    def test_escenarios_minimos(self):
        nombres = {e["nombre"] for e in self.v["escenarios"]}
        self.assertTrue({"cobro", "bloqueo", "clave_equivocada", "mac_respuesta_alterada", "datos_cifrados_alterados",
                         "retirada_al_escribir", "escribir_sin_autenticar", "sw_error_lectura"} <= nombres)

    def test_lo_leido_es_el_area_y_lo_escrito(self):
        cobro = next(e for e in self.v["escenarios"] if e["nombre"] == "cobro")
        area = bytearray(H(cobro["area_inicial"]))
        self.assertEqual(cobro["pasos"][1]["resultado"], area.hex())
        area[52:72] = H(cobro["pasos"][2]["datos"])
        self.assertEqual(cobro["pasos"][3]["resultado"], area.hex())
        self.assertEqual(cobro["k1"], cobro["k1_tarjeta"])

    def test_vectores_ev2(self):
        v = self.v["ev2"]
        (t14,) = v["autenticacion"]
        self.assertEqual(ev2.claves_sesion(H(t14["k"]), H(t14["rnd_a"]), H(t14["rnd_b"])),
                         (H(t14["ses_auth_enc"]), H(t14["ses_auth_mac"])))
        for c in v["comandos"]:
            s = ev2.Sesion(H(c["clave_enc"]), H(c["clave_mac"]), H(c["ti"]), c["cmd_ctr"])
            self.assertEqual(s.cifrar_comando(H(c["datos_claro"])).hex(), c["datos_cifrados"])
            self.assertEqual(s.mac_comando(H(c["ins"])[0], H(c["cabecera"]), H(c["datos_cifrados"])).hex(),
                             c["mac_comando"])
        for r in v["respuestas"]:
            s = ev2.Sesion(H(r["clave_enc"]), H(r["clave_mac"]), H(r["ti"]), r["cmd_ctr"])
            self.assertEqual(s.mac_respuesta(r["codigo"], H(r["datos_cifrados"])).hex(), r["mac"])
            if r["datos_claro"]:
                self.assertEqual(s.descifrar_respuesta(H(r["datos_cifrados"])).hex(), r["datos_claro"])
        self.assertEqual([len(H(x["relleno"])) for x in v["relleno"]], [16, 16, 32, 32])
        for x in v["relleno"]:
            self.assertEqual(ev2.rellenar(H(x["claro"])).hex(), x["relleno"])
        for x in v["truncado"]:
            self.assertEqual(ev2.truncar_mac(H(x["cmac"])).hex(), x["mac"])


if __name__ == "__main__":
    unittest.main()
