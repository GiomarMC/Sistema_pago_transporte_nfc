#!/usr/bin/env python3
"""Genera docs/contratos/vectores_424.json (M1-07, #41): trazas APDU de la NTAG 424 DNA para el firmware.

Ejecuta el controlador Python REAL (tarjeta/ntag424.py, Tarjeta424) contra el simulador (tarjeta/simulador424.py,
M1-03) con todo el azar fijado (rng derivados de una semilla, nunca os.urandom), graba cada APDU enviada y la
respuesta recibida, y guarda además qué devolvió o qué error lanzó cada operación C3. El controlador C++ de la ESP32
debe reproducir cada escenario byte a byte: el mismo orden de APDU, los mismos resultados y los mismos errores.
Claves, UID y datos son solo de prueba. Determinista: las mismas entradas dan el mismo archivo.

Formato del JSON (todo en hexadecimal minúscula, sin espacios):
  "ev2":        vectores de la criptografía EV2 (AN12196 Rev. 2.0 y valores calculados con tarjeta/ev2.py)
    "autenticacion": [ AN12196 tabla 14: k, rnd_a, rnd_b, e_rnd_b (E(K, RndB) que manda la tarjeta),
                       parte2 (E(K, RndA || RndB rotado a la izquierda) que manda el lector), respuesta
                       (E(K, TI || RndA rotado a la derecha || PDcap2 || PCDcap2)), ti, ses_auth_enc, ses_auth_mac ]
    "comandos":      [ {clave_enc, clave_mac, ti, cmd_ctr, ins, cabecera, datos_claro, datos_cifrados,
                        mac_comando}: cifrar_comando() con el CmdCtr indicado y mac_comando(ins, cabecera, datos_cifrados) ]
    "respuestas":    [ {clave_enc, clave_mac, ti, cmd_ctr, codigo, datos_claro, datos_cifrados, mac}: cmd_ctr YA es el
                        de la respuesta (el del comando + 1); mac = mac_respuesta(codigo, datos_cifrados);
                        datos_claro/datos_cifrados vacíos = respuesta sin datos ]
    "relleno":       [ {claro, relleno} ISO/IEC 9797-1 método 2 (siempre 80h y ceros hasta múltiplo de 16) ]
    "truncado":      [ {cmac, mac}: los 8 bytes de índice impar del CMAC de 16 ]
  "escenarios": lista de
    nombre, descripcion
    uid                 UID de 7 bytes de la tarjeta
    k1, k2              claves (ya diversificadas) que usa el LECTOR; k1_tarjeta, k2_tarjeta las que tiene la tarjeta
    rnd_a               lista de los RndA (16 B) que devolvió rng(16) del lector, en el orden en que se pidieron
    area_inicial        los 72 B del archivo 03 al empezar (cabecera 24 B, registros A en 32 y B en 52)
    pasos               operaciones C3 en orden: {"op": "autenticar" | "leer_area" | "escribir_cabecera" |
                        "escribir_registro" | "reiniciar_sesion", "indice"? (registro 0 o 1), "datos"? (lo que se escribe),
                        "resultado"? (lo que devolvió leer_area), "error"? (nombre, abajo), "sw"? (4 hex, solo con
                        COMANDO_RECHAZADO)}. Todos los pasos se ejecutan aunque uno falle (la sesión se pierde).
    traza               TODAS las APDU del escenario, en orden: {"apdu": hex, "respuesta": hex | null}; null = el
                        canal no devolvió nada (tarjeta retirada)
  Nombres de error (los lanza el Python real; ver clasificar()): SIN_RESPUESTA (tarjeta retirada), AUTENTICACION_RECHAZADA,
  TARJETA_AJENA (RndA devuelto no coincide), COMANDO_RECHAZADO (SW distinto de 9100 / 9000; con "sw"), INTEGRIDAD (MAC o
  relleno de la respuesta incorrectos), VERIFICACION (la relectura tras escribir_registro no coincide), SIN_SESION (hace
  falta autenticar), PARAMETRO (índice o longitud inválidos; sin tráfico), RESPUESTA_INVALIDA (la tarjeta respondió algo
  que no cumple el formato: menos de 2 bytes, o ReadData con una longitud distinta de la pedida).

    cd transporte && python3 generar_vectores_424.py            # reescribe el archivo
    cd transporte && python3 generar_vectores_424.py --comprobar  # falla si no coincide
"""

import argparse
import copy
import hashlib
import json
import sys
from datetime import date, datetime, timezone
from pathlib import Path

from tarjeta import an10922, ev2, formato
from tarjeta import apdu424 as a
from tarjeta.base import AutenticacionRechazada, ErrorTarjeta, TarjetaAjena
from tarjeta.ntag424 import NTAG424, ComandoRechazado, Tarjeta424
from tarjeta.simulador424 import Simulador424

import personalizar_424
from tests import test_ev2

SALIDA = Path(__file__).resolve().parents[1] / "docs" / "contratos" / "vectores_424.json"
H = bytes.fromhex

UID = H("04b3e121ca2a81")
VERSION = 1
MAESTRAS = {0: bytes(16), 1: bytes([0x22]) * 16, 2: bytes([0x11]) * 16, 3: bytes([0x33]) * 16, 4: bytes([0x44]) * 16}
CLAVE_FIRMA = bytes([0x5A]) * 32  # clave del formato (firmas de cabecera y registros), solo de prueba
ERRORES = ("SIN_RESPUESTA", "AUTENTICACION_RECHAZADA", "TARJETA_AJENA", "COMANDO_RECHAZADO", "INTEGRIDAD",
           "VERIFICACION", "SIN_SESION", "PARAMETRO", "RESPUESTA_INVALIDA")


# --- Azar determinista -----------------------------------------------------------------

class Flujo:
    """rng(n) determinista (n <= 32): SHA-256(semilla || contador). Guarda lo que entregó."""

    def __init__(self, semilla: str):
        self._semilla, self._n, self.entregado = semilla.encode(), 0, []

    def __call__(self, n: int) -> bytes:
        assert n <= 32
        valor = hashlib.sha256(self._semilla + self._n.to_bytes(4, "big")).digest()[:n]
        self._n += 1
        self.entregado.append(valor)
        return valor


def rng_fijo(valores):
    pendientes = list(valores)

    def rng(n):
        valor = pendientes.pop(0)
        assert len(valor) == n
        return valor
    return rng


# --- Datos de la tarjeta ---------------------------------------------------------------

def _cabecera(estado=formato.ACTIVA) -> formato.Cabecera:
    return formato.Cabecera(1234, 5678, 1, date(2026, 11, 1), estado)


def _registro(saldo: int, operacion: int, minuto: int) -> formato.Registro:
    return formato.Registro(saldo, operacion, datetime(2026, 12, 1, 8, minuto, tzinfo=timezone.utc), 7, 0)


def area_emitida() -> bytes:
    """Cabecera activa y registro A (op 1, saldo 1000); el B, vacío (ceros)."""
    cab = _cabecera()
    area = bytearray(formato.TAM_AREA)
    area[0:24] = cab.a_bytes(UID, CLAVE_FIRMA)
    area[32:52] = _registro(1000, 1, 0).a_bytes(UID, CLAVE_FIRMA, cab)
    return bytes(area)


def registro_b() -> bytes:
    """Lo que cobra el validador en la ranura libre (B): op 2, saldo 850."""
    return _registro(850, 2, 30).a_bytes(UID, CLAVE_FIRMA, _cabecera())


def cabecera_bloqueada() -> bytes:
    return _cabecera(formato.BLOQUEADA).a_bytes(UID, CLAVE_FIRMA)


def _tarjeta_personalizada() -> Simulador424:
    """Simulador424 personalizado con personalizar_424 (claves diversificadas, ajustes del archivo 03 y NDEF)."""
    flujo = Flujo("personalizacion")
    sim = Simulador424(uid=UID, rng=flujo)
    chip = NTAG424(sim.transmitir, UID, rng=flujo)
    personalizar_424.personalizar(chip, personalizar_424.Maestras(MAESTRAS, VERSION), salida=lambda _: None)
    sim.acercar()
    return sim


def claves_del_lector() -> tuple[bytes, bytes]:
    return (an10922.diversificar_aes128(MAESTRAS[1], UID, 1, VERSION),
            an10922.diversificar_aes128(MAESTRAS[2], UID, 2, VERSION))


# --- Ejecución de las operaciones C3 ------------------------------------------------------

def clasificar(e: Exception) -> tuple[str, int | None]:
    """(nombre de error, sw) según la excepción REAL del Python. Sigue __cause__: _para_escribir() envuelve en un
    ErrorTarjeta genérico lo que falla al reautenticar con K2 y el tipo original solo queda en la causa."""
    if isinstance(e, ev2.ErrorIntegridad):
        return "INTEGRIDAD", None
    if isinstance(e, ComandoRechazado):
        return "COMANDO_RECHAZADO", e.sw
    if isinstance(e, AutenticacionRechazada):
        return "AUTENTICACION_RECHAZADA", None
    if isinstance(e, TarjetaAjena):
        return "TARJETA_AJENA", None
    if isinstance(e, a.TarjetaRetirada):
        return "SIN_RESPUESTA", None
    if isinstance(e, ValueError):
        return "PARAMETRO", None
    if isinstance(e, ErrorTarjeta):
        causa = e.__cause__
        # un ValueError de causa (respuesta demasiado corta) no es un parámetro inválido del llamador
        if isinstance(causa, Exception) and (not isinstance(causa, ValueError) or isinstance(causa, ev2.ErrorIntegridad)):
            try:
                return clasificar(causa)
            except AssertionError:
                pass
        texto = str(e)
        for fragmento, nombre in (("se perdió la comunicación", "SIN_RESPUESTA"),
                                  ("verificación de escritura", "VERIFICACION"),
                                  ("hace falta autenticar", "SIN_SESION"),
                                  ("MAC de la respuesta incorrecto", "INTEGRIDAD"),
                                  ("respuesta sin MAC", "INTEGRIDAD"),
                                  ("demasiado corta", "RESPUESTA_INVALIDA"),
                                  ("en lugar de", "RESPUESTA_INVALIDA")):
            if fragmento in texto:
                return nombre, None
    raise AssertionError(f"excepción sin clasificar: {type(e).__name__}: {e}")


def ejecutar(uid: bytes, k1: bytes, k2: bytes, rng, pasos: list, transmitir, al_crear=None) -> list:
    """Ejecuta los pasos con el controlador Python real sobre `transmitir`. Devuelve los pasos con "resultado"
    (leer_area) o "error" (y "sw") rellenados. `rng` da RndA. Lo usan el generador (simulador) y las pruebas (traza grabada)."""
    chip = NTAG424(transmitir, uid, rng=rng)
    if al_crear is not None:
        al_crear(chip)
    tarjeta = Tarjeta424(chip, lambda _uid: (k1, k2))
    salida = []
    for paso in pasos:
        paso = {k: v for k, v in paso.items() if k not in ("resultado", "error", "sw")}
        datos = H(paso["datos"]) if "datos" in paso else None
        try:
            if paso["op"] == "autenticar":
                tarjeta.autenticar()
            elif paso["op"] == "leer_area":
                paso["resultado"] = tarjeta.leer_area().hex()
            elif paso["op"] == "escribir_cabecera":
                tarjeta.escribir_cabecera(datos)
            elif paso["op"] == "escribir_registro":
                tarjeta.escribir_registro(paso["indice"], datos)
            elif paso["op"] == "reiniciar_sesion":
                tarjeta.reiniciar_sesion()
            else:
                raise AssertionError(paso["op"])
        except Exception as e:  # noqa: BLE001 - se clasifica o se rechaza en clasificar()
            paso["error"], sw = clasificar(e)
            if sw is not None:
                paso["sw"] = f"{sw:04x}"
        salida.append(paso)
    return salida


class Grabador:
    """Canal entre el controlador y el simulador: graba la traza y puede alterar la respuesta de una APDU, o
    retirar la tarjeta antes de ella. `alterar` = {n.º de APDU: f(chip, apdu, respuesta) -> respuesta}."""

    def __init__(self, sim: Simulador424, alterar=None, retirar_en=None):
        self.sim, self.alterar, self.retirar_en = sim, alterar or {}, retirar_en
        self.traza, self.chip = [], None

    def transmitir(self, apdu: bytes) -> bytes:
        n = len(self.traza)
        if n == self.retirar_en:
            self.sim.cortar_en_byte = len(apdu) - 1  # el simulador la retira (TarjetaRetirada), sin aplicar nada
        try:
            respuesta = self.sim.transmitir(apdu)
        except a.TarjetaRetirada:
            self.traza.append({"apdu": apdu.hex(), "respuesta": None})
            raise
        if n in self.alterar:
            respuesta = self.alterar[n](self.chip, apdu, respuesta)
        self.traza.append({"apdu": apdu.hex(), "respuesta": respuesta.hex()})
        return respuesta


# Alteraciones de la respuesta (lo que "devolvería" una tarjeta defectuosa o un canal con ruido)

def _con_sw(sw: str, datos: bytes = b""):
    return lambda chip, apdu, resp: datos + H(sw)


def _cambiar_byte(pos: int):
    def f(chip, apdu, resp):
        r = bytearray(resp)
        r[pos] ^= 0x01
        return bytes(r)
    return f


def _respuesta_valida(chip, datos: bytes) -> bytes:
    """Respuesta Full correctamente cifrada y con MAC bueno para la sesión abierta (datos en claro a elección)."""
    sesion = chip.sesion.avanzada()
    cifrado = sesion.cifrar_respuesta(datos) if datos else b""
    return cifrado + sesion.mac_respuesta(a.OPERATION_OK, cifrado) + H("9100")


def _forjada(datos_de):
    return lambda chip, apdu, resp: _respuesta_valida(chip, datos_de(chip, resp))


def _relleno_roto(chip, apdu, resp):
    """Cambia un byte del último bloque cifrado y recalcula el MAC: el MAC pasa y falla el relleno."""
    cifrado = bytearray(resp[:-10])
    cifrado[-1] ^= 0x01
    sesion = chip.sesion.avanzada()
    return bytes(cifrado) + sesion.mac_respuesta(a.OPERATION_OK, bytes(cifrado)) + H("9100")


def _auth_ajena(clave: bytes):
    """Respuesta final de AuthenticateEV2First cifrada bien con K pero con otro RndA' (la tarjeta no la conoce)."""
    def f(chip, apdu, resp):
        claro = H("aabbccdd") + bytes(range(0x40, 0x50)) + bytes(12)
        return ev2.aes_cbc_cifrar(clave, ev2.IV_CERO, claro) + H("9100")
    return f


# --- Escenarios ----------------------------------------------------------------------

def _paso(op, **kw) -> dict:
    return {"op": op, **kw}


_PERSONALIZADA = []


def _escenario(nombre, descripcion, pasos, alterar=None, retirar_en=None, area=None, k1=None, k2=None) -> dict:
    """Corre los pasos contra una copia de la tarjeta personalizada y devuelve el escenario completo.
    k1/k2: claves que usa el lector si no son las buenas (la tarjeta conserva las suyas)."""
    if not _PERSONALIZADA:
        _PERSONALIZADA.append(_tarjeta_personalizada())
    area = area if area is not None else area_emitida()
    k1_tarjeta, k2_tarjeta = claves_del_lector()
    sim = copy.deepcopy(_PERSONALIZADA[0])
    sim.archivos[3].datos[:formato.TAM_AREA] = area
    sim._rng = Flujo(f"simulador-{nombre}")
    grabador = Grabador(sim, alterar, retirar_en)
    flujo = Flujo(f"lector-{nombre}")
    pasos = ejecutar(UID, k1 or k1_tarjeta, k2 or k2_tarjeta, flujo, pasos, grabador.transmitir,
                     lambda chip: setattr(grabador, "chip", chip))
    return {"nombre": nombre, "descripcion": descripcion, "uid": UID.hex(), "k1": (k1 or k1_tarjeta).hex(),
            "k2": (k2 or k2_tarjeta).hex(), "k1_tarjeta": k1_tarjeta.hex(), "k2_tarjeta": k2_tarjeta.hex(),
            "rnd_a": [v.hex() for v in flujo.entregado], "area_inicial": area.hex(), "pasos": pasos,
            "traza": grabador.traza}


def _errores(escenario: dict) -> list:
    return [p.get("error") for p in escenario["pasos"]]


def escenarios() -> list:
    reg = registro_b().hex()
    k1, k2 = claves_del_lector()
    k1_mala = an10922.diversificar_aes128(bytes([0x23]) + bytes([0x22]) * 15, UID, 1, VERSION)
    k2_mala = an10922.diversificar_aes128(bytes([0x12]) + bytes([0x11]) * 15, UID, 2, VERSION)
    autenticar, leer = _paso("autenticar"), _paso("leer_area")
    escribir = _paso("escribir_registro", indice=1, datos=reg)
    # Índices de APDU: autenticar = 0 (ISOSelect), 1 y 2 (AuthEV2First); reautenticar con K2 = 2 más; luego ReadData
    # y WriteData. Cada alteración comprueba el INS de la APDU que toca.

    def solo(ins, f):
        def g(chip, apdu, resp):
            assert apdu[1] == ins, (apdu.hex(), ins)
            return f(chip, apdu, resp)
        return g

    L, E = a.INS_READ_DATA, a.INS_WRITE_DATA
    lista = [
        _escenario("cobro", "Cobro completo: autenticar con K1, leer el área, escribir la ranura libre (B) con "
                   "reautenticación con K2, WriteData y relectura de verificación, y leer el área otra vez.",
                   [autenticar, leer, escribir, leer]),
        _escenario("bloqueo", "Bloqueo de la tarjeta: autenticar, leer el área, escribir la cabecera con estado "
                   "bloqueada (reautentica con K2) y volver a leer el área.",
                   [autenticar, leer, _paso("escribir_cabecera", datos=cabecera_bloqueada().hex()), leer]),
        _escenario("clave_equivocada", "El lector usa una K1 que no es la de la tarjeta: la tarjeta responde 91 AE "
                   "a la segunda parte de AuthenticateEV2First.", [autenticar, leer], k1=k1_mala),
        _escenario("clave_escritura_equivocada", "K1 buena pero K2 errónea: la reautenticación de escribir_registro "
                   "es rechazada (el Python la envuelve en un ErrorTarjeta genérico, el tipo queda en __cause__).",
                   [autenticar, escribir, leer], k2=k2_mala),
        _escenario("mac_respuesta_alterada", "Un bit del MAC de la respuesta de ReadData (leer_area) está cambiado.",
                   [autenticar, leer], alterar={3: solo(L, _cambiar_byte(-3))}),
        _escenario("datos_cifrados_alterados", "Un bit del criptograma de la respuesta de ReadData está cambiado: "
                   "el MAC (que cubre el criptograma) falla antes de descifrar.", [autenticar, leer],
                   alterar={3: solo(L, _cambiar_byte(5))}),
        _escenario("relleno_invalido", "Un bit del último bloque cifrado de ReadData cambiado y el MAC recalculado "
                   "con las claves de sesión: el MAC pasa y falla el relleno al descifrar.", [autenticar, leer],
                   alterar={3: solo(L, _relleno_roto)}),
        _escenario("respuesta_sin_mac", "ReadData responde 3 bytes + 91 00: menos que un MAC de 8 bytes.",
                   [autenticar, leer], alterar={3: solo(L, _con_sw("9100", b"\x01\x02\x03"))}),
        _escenario("lectura_longitud_distinta", "ReadData responde, con cifrado y MAC válidos, 71 bytes en lugar "
                   "de 72.", [autenticar, leer], alterar={3: solo(L, _forjada(lambda chip, r: bytes(range(71))))}),
        _escenario("respuesta_de_un_byte", "ReadData responde un solo byte (91): ni siquiera cabe el SW.",
                   [autenticar, leer], alterar={3: solo(L, lambda chip, apdu, resp: b"\x91")}),
        _escenario("retirada_al_escribir", "La tarjeta se retira al recibir la WriteData: el canal no responde "
                   "(respuesta null) y la sesión se pierde, así que leer_area ya no tiene sesión.",
                   [autenticar, escribir, leer], retirar_en=5),
        _escenario("retirada_al_autenticar", "La tarjeta se retira al recibir AuthenticateEV2First.",
                   [autenticar], retirar_en=1),
        _escenario("escribir_sin_autenticar", "escribir_registro sin autenticar: error sin tráfico.", [escribir]),
        _escenario("reiniciar_y_escribir", "Tras reiniciar_sesion (ISOSelect) la sesión se pierde: escribir_registro "
                   "falla sin más tráfico.", [autenticar, _paso("reiniciar_sesion"), escribir]),
        _escenario("parametros_invalidos", "Índice de registro 2, registro de 19 bytes y cabecera de 23 bytes: "
                   "PARAMETRO sin tráfico.",
                   [_paso("escribir_registro", indice=2, datos=reg),
                    _paso("escribir_registro", indice=0, datos=reg[:-2]),
                    _paso("escribir_cabecera", datos=cabecera_bloqueada().hex()[:-2])]),
        _escenario("sw_error_lectura", "La tarjeta responde 91 9D (permiso denegado) a ReadData.",
                   [autenticar, leer, leer], alterar={3: solo(L, _con_sw("919d"))}),
        _escenario("sw_error_escritura", "La tarjeta responde 91 9D (permiso denegado) a WriteData.",
                   [autenticar, escribir], alterar={5: solo(E, _con_sw("919d"))}),
        _escenario("seleccion_rechazada", "ISOSelectFile del DF responde 6A 82 (no encontrado).",
                   [autenticar], alterar={0: lambda chip, apdu, resp: H("6a82")}),
        _escenario("auth_respuesta_incompleta", "La primera parte de AuthenticateEV2First trae 8 bytes en lugar "
                   "de 16 (con 91 AF).", [autenticar],
                   alterar={1: lambda chip, apdu, resp: resp[:8] + resp[-2:]}),
        _escenario("tarjeta_ajena", "La tarjeta acepta la clave pero su respuesta final no contiene RndA "
                   "rotado (cifrada con K1 con otros datos).", [autenticar],
                   alterar={2: _auth_ajena(k1)}),
        _escenario("verificacion_fallida", "La relectura tras escribir_registro devuelve, con MAC y cifrado "
                   "válidos, un registro distinto del escrito.", [autenticar, escribir],
                   alterar={6: solo(L, _forjada(lambda chip, r: bytes(20)))}),
    ]
    return lista


def _comprobar_escenarios(lista: list) -> None:
    esperado = {
        "cobro": [None] * 4, "bloqueo": [None] * 4, "clave_equivocada": ["AUTENTICACION_RECHAZADA", "SIN_SESION"],
        "clave_escritura_equivocada": [None, "AUTENTICACION_RECHAZADA", "SIN_SESION"],
        "mac_respuesta_alterada": [None, "INTEGRIDAD"], "datos_cifrados_alterados": [None, "INTEGRIDAD"],
        "relleno_invalido": [None, "INTEGRIDAD"], "respuesta_sin_mac": [None, "INTEGRIDAD"],
        "lectura_longitud_distinta": [None, "RESPUESTA_INVALIDA"], "respuesta_de_un_byte": [None, "RESPUESTA_INVALIDA"],
        "retirada_al_escribir": [None, "SIN_RESPUESTA", "SIN_SESION"], "retirada_al_autenticar": ["SIN_RESPUESTA"],
        "escribir_sin_autenticar": ["SIN_SESION"], "reiniciar_y_escribir": [None, None, "SIN_SESION"],
        "parametros_invalidos": ["PARAMETRO"] * 3, "sw_error_lectura": [None, "COMANDO_RECHAZADO", "SIN_SESION"],
        "sw_error_escritura": [None, "COMANDO_RECHAZADO"], "seleccion_rechazada": ["COMANDO_RECHAZADO"],
        "auth_respuesta_incompleta": ["AUTENTICACION_RECHAZADA"], "tarjeta_ajena": ["TARJETA_AJENA"],
        "verificacion_fallida": [None, "VERIFICACION"],
    }
    assert [e["nombre"] for e in lista] == list(esperado), [e["nombre"] for e in lista]
    for e in lista:
        assert _errores(e) == esperado[e["nombre"]], (e["nombre"], _errores(e))


# --- Vectores EV2 --------------------------------------------------------------------

def vectores_ev2() -> dict:
    t = test_ev2

    def asegurar(real, esperado):
        assert real == esperado, (real, esperado)
    enc, mac = ev2.claves_sesion(t.K0_FABRICA, t.RND_A, t.RND_B)
    asegurar((enc, mac), (t.ENC_T14, t.MAC_T14))
    autenticacion = [{
        "fuente": "AN12196 §5.6, tabla 14", "k": t.K0_FABRICA.hex(), "rnd_a": t.RND_A.hex(), "rnd_b": t.RND_B.hex(),
        "e_rnd_b": t.E_RND_B.hex(), "parte2": t.E_RND_A_RND_B.hex(), "respuesta": t.E_RESPUESTA_AUTH.hex(),
        "ti": t.TI_T14.hex(), "ses_auth_enc": enc.hex(), "ses_auth_mac": mac.hex()}]
    asegurar(ev2.aes_cbc_cifrar(t.K0_FABRICA, ev2.IV_CERO, t.RND_A + ev2.rotar_izquierda(t.RND_B)), t.E_RND_A_RND_B)

    claro18 = H("4000E0C1F121200000430000430000")
    s18 = ev2.Sesion(t.ENC_T14, t.MAC_T14, t.TI_T14, cmd_ctr=1)
    c18 = s18.cifrar_comando(claro18)
    asegurar(c18, H("61B6D97903566E84C3AE5274467E89EA"))
    m18 = s18.mac_comando(0x5F, b"\x02", c18)
    asegurar(m18, H("D799B7C1A0EF7A04"))
    comandos = [{"fuente": "AN12196 §5.9, tabla 18 (ChangeFileSettings del archivo 02)",
                 "clave_enc": t.ENC_T14.hex(), "clave_mac": t.MAC_T14.hex(), "ti": t.TI_T14.hex(), "cmd_ctr": 1,
                 "ins": "5f", "cabecera": "02", "datos_claro": claro18.hex(), "datos_cifrados": c18.hex(),
                 "mac_comando": m18.hex()}]

    def respuesta(fuente, ctr_comando, claro=b"", enc=t.ENC_T14, mac=t.MAC_T14, ti=t.TI_T14):
        s = ev2.Sesion(enc, mac, ti, cmd_ctr=ctr_comando).avanzada()
        cifrado = s.cifrar_respuesta(claro) if claro else b""
        return {"fuente": fuente, "clave_enc": enc.hex(), "clave_mac": mac.hex(), "ti": ti.hex(),
                "cmd_ctr": s.cmd_ctr, "codigo": 0, "datos_claro": claro.hex(), "datos_cifrados": cifrado.hex(),
                "mac": s.mac_respuesta(0, cifrado).hex()}
    r17 = respuesta("AN12196 §5.8.2, tabla 17 (WriteData, CmdCtr 0)", 0)
    asegurar(r17["mac"], "fc222e5f7a542452")
    r18 = respuesta("AN12196 §5.9, tabla 18 (ChangeFileSettings, CmdCtr 1)", 1)
    asegurar(r18["mac"], "57bff87b1241e93d")
    propia = respuesta("calculado con tarjeta/ev2.py (no oficial): 20 bytes de datos, CmdCtr 5", 5, bytes(range(20)))
    larga = respuesta("calculado con tarjeta/ev2.py (no oficial): 72 bytes (leer_area), CmdCtr 0", 0, bytes(range(72)))
    respuestas = [r17, r18, propia, larga]

    relleno = [{"claro": bytes(range(n)).hex(), "relleno": ev2.rellenar(bytes(range(n))).hex()}
               for n in (0, 15, 16, 17)]
    cmacs = [H("EA5D2E0CBFE24C0BCBCD501D21060EE6"), mac, bytes(range(16))]
    asegurar(ev2.truncar_mac(cmacs[0]), H("5D0CE20BCD1D06E6"))
    truncado = [{"cmac": c.hex(), "mac": ev2.truncar_mac(c).hex()} for c in cmacs]
    return {"autenticacion": autenticacion, "comandos": comandos, "respuestas": respuestas, "relleno": relleno,
            "truncado": truncado}


def vectores() -> dict:
    lista = escenarios()
    _comprobar_escenarios(lista)
    return {
        "descripcion": ("Trazas APDU de la NTAG 424 DNA (M1-07, #41): el controlador Python real contra Simulador424 con "
                        "azar fijo. UID, claves y datos son de prueba. Formato en la cabecera de "
                        "transporte/generar_vectores_424.py."),
        "ev2": vectores_ev2(),
        "escenarios": lista,
    }


def texto() -> str:
    return json.dumps(vectores(), indent=2, ensure_ascii=False) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--comprobar", action="store_true", help="no escribe: falla si el archivo no coincide")
    args = ap.parse_args()
    nuevo = texto()
    if args.comprobar:
        if not SALIDA.exists() or SALIDA.read_text(encoding="utf-8") != nuevo:
            sys.exit(f"{SALIDA} no coincide con el generador")
        print(f"{SALIDA.name}: coincide")
        return
    SALIDA.write_text(nuevo, encoding="utf-8")
    print(f"Escrito {SALIDA} ({len(nuevo)} bytes)")


if __name__ == "__main__":
    main()
