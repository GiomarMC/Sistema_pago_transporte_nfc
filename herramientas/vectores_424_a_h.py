"""
Convierte docs/contratos/vectores_424.json (lo genera transporte/generar_vectores_424.py, M1-07) en
pantalla_esp32/test/test_tarjeta424/vectores.h, para que el controlador C++ de la NTAG 424 (M1-07, #41) reproduzca
las trazas APDU del controlador Python.

Uso (desde la raíz del repositorio):
    python3 herramientas/vectores_424_a_h.py               # escribe vectores.h
    python3 herramientas/vectores_424_a_h.py --comprobar   # falla si vectores.h no coincide con el JSON
"""

import argparse
import json
import sys
from pathlib import Path

RAIZ = Path(__file__).resolve().parent.parent
ENTRADA = RAIZ / "docs" / "contratos" / "vectores_424.json"
SALIDA = RAIZ / "pantalla_esp32" / "test" / "test_tarjeta424" / "vectores.h"

ERRORES = ("SIN_RESPUESTA", "AUTENTICACION_RECHAZADA", "TARJETA_AJENA", "COMANDO_RECHAZADO", "INTEGRIDAD",
           "VERIFICACION", "SIN_SESION", "PARAMETRO", "RESPUESTA_INVALIDA")

CABECERA = """\
// Trazas APDU de la NTAG 424 DNA (M1-07, #41): el controlador Python real contra Simulador424, con claves de PRUEBA.
// Generado automáticamente por herramientas/vectores_424_a_h.py desde docs/contratos/vectores_424.json: no editar a mano.
//
// Formato (C++11, sin STL; todos los datos son arreglos `static const uint8_t` y punteros a ellos):
//   - Ev2Autenticacion, Ev2Comando, Ev2Respuesta, Ev2Relleno, Ev2Truncado: vectores de la criptografía EV2
//     (AN12196 y valores calculados por tarjeta/ev2.py); ver los comentarios de cada struct.
//   - Escenario: una sesión completa con la tarjeta.
//       uid           7 B; k1, k2 (16 B) son las claves diversificadas que usa el LECTOR;
//       rndA          nRndA bloques de 16 B seguidos: lo que debe devolver rng(16) del lector, en orden
//                     (la 1.ª autenticación usa el 1.º, la reautenticación con K2 el 2.º...);
//       pasos         operaciones C3 en orden. Se ejecutan TODAS, aunque una falle (la sesión se pierde);
//       traza         todas las APDU del escenario en orden; el lector falso compara la APDU que envía el controlador
//                     con `apdu` y devuelve `respuesta` (SW incluido). hayRespuesta == false: el canal no devolvió nada
//                     (tarjeta retirada) y el controlador debe dar SIN_RESPUESTA. Al terminar no debe quedar traza sin usar.
//   - Paso: op es "autenticar", "leer_area", "escribir_cabecera", "escribir_registro" o "reiniciar_sesion";
//       indice (registro 0 o 1) vale -1 si no aplica; datos/largoDatos: lo que se escribe (largoDatos 0 si no aplica);
//       resultado/largoResultado: lo que debe devolver leer_area (largo 0 si el paso falla o no lee);
//       error: nullptr si el paso termina bien, o el nombre de ErrorEsperado (cadena, ver abajo);
//       sw: el SW (p. ej. 0x919D) cuando error == "COMANDO_RECHAZADO", y 0 en el resto.
//   - Nombres de error (el C++ los mapea a su `enum class`):
//       SIN_RESPUESTA            el canal no devolvió nada (tarjeta retirada)
//       AUTENTICACION_RECHAZADA  AuthenticateEV2First rechazado o con respuesta de tamaño inválido; también cuando la
//                                reautenticación con K2 de escribir_* falla por eso
//       TARJETA_AJENA            la tarjeta aceptó la clave pero RndA devuelto no coincide
//       COMANDO_RECHAZADO        SW distinto de 9100 (nativos) o 9000 (ISOSelectFile); ver `sw`
//       INTEGRIDAD               MAC de la respuesta incorrecto, respuesta más corta que un MAC o relleno inválido
//       VERIFICACION             la relectura tras escribir_registro no coincide con lo escrito
//       SIN_SESION               hace falta autenticar antes (también tras un error, que pierde la sesión)
//       PARAMETRO                índice de registro o longitud de datos inválidos (sin tráfico)
//       RESPUESTA_INVALIDA       la tarjeta respondió algo que no cumple el formato: una respuesta de
//                                menos de 2 bytes, o un ReadData con una longitud distinta de la pedida
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace vectores424 {

// AN12196 tabla 14: AuthenticateEV2First con la clave k (16 B). eRndB lo manda la tarjeta (E(K, RndB)); parte2 el lector;
// respuesta (32 B) la tarjeta: E(K, TI || RndA rotado a la derecha || PDcap2 || PCDcap2). ti 4 B; sesEnc, sesMac 16 B.
struct Ev2Autenticacion {
  const char *fuente;
  const uint8_t *k, *rndA, *rndB, *eRndB, *parte2, *respuesta, *ti, *sesEnc, *sesMac;
};
// cifrar_comando() con el CmdCtr indicado (datos en claro -> datosCifrados) y MAC del comando (8 B) sobre
// ins || cmdCtr(2, LSB primero) || ti || cabecera || datosCifrados.
struct Ev2Comando {
  const char *fuente;
  const uint8_t *claveEnc, *claveMac, *ti;
  uint16_t cmdCtr;
  uint8_t ins;
  const uint8_t *cabecera;
  size_t largoCabecera;
  const uint8_t *datosClaro;
  size_t largoDatosClaro;
  const uint8_t *datosCifrados;
  size_t largoDatosCifrados;
  const uint8_t *macComando;
};
// Respuesta: cmdCtr YA es el de la respuesta (el del comando + 1); mac = MAC de la respuesta (8 B) sobre
// codigo || cmdCtr(2) || ti || datosCifrados. largo 0 = respuesta sin datos.
struct Ev2Respuesta {
  const char *fuente;
  const uint8_t *claveEnc, *claveMac, *ti;
  uint16_t cmdCtr;
  uint8_t codigo;
  const uint8_t *datosClaro;
  size_t largoDatosClaro;
  const uint8_t *datosCifrados;
  size_t largoDatosCifrados;
  const uint8_t *mac;
};
// Relleno ISO/IEC 9797-1 método 2 (siempre 80h y ceros hasta múltiplo de 16)
struct Ev2Relleno { const uint8_t *claro; size_t largoClaro; const uint8_t *relleno; size_t largoRelleno; };
// MAC truncado: los 8 bytes de índice impar (1, 3, ..., 15) del CMAC de 16 B
struct Ev2Truncado { const uint8_t *cmac, *mac; };

struct Paso {
  const char *op;
  int8_t indice;
  const uint8_t *datos;
  size_t largoDatos;
  const uint8_t *resultado;
  size_t largoResultado;
  const char *error;
  uint16_t sw;
};
struct Intercambio {
  const uint8_t *apdu;
  size_t largoApdu;
  bool hayRespuesta;
  const uint8_t *respuesta;
  size_t largoRespuesta;
};
struct Escenario {
  const char *nombre, *descripcion;
  const uint8_t *uid, *k1, *k2;
  const uint8_t *rndA;
  size_t nRndA;
  const uint8_t *areaInicial;  // 72 B del archivo 03 al empezar
  const Paso *pasos;
  size_t nPasos;
  const Intercambio *traza;
  size_t nTraza;
};

"""


def bytes_c(nombre: str, datos: bytes) -> str:
    cuerpo = ", ".join(f"0x{b:02X}" for b in datos)
    # Un arreglo de 0 bytes no es C++ válido: se reserva 1 y el largo va aparte
    return f"static const uint8_t {nombre}[{max(len(datos), 1)}] = {{{cuerpo or '0x00'}}};"


def cadena_c(texto: str) -> str:
    return '"' + texto.replace("\\", "\\\\").replace('"', '\\"') + '"'


def tabla(tipo: str, nombre: str, filas: list) -> list:
    if not filas:
        return [f"static const {tipo} *const {nombre} = nullptr;", f"static const size_t N_{nombre} = 0;", ""]
    return [f"static const {tipo} {nombre}[] = {{", *filas, "};",
            f"static const size_t N_{nombre} = sizeof({nombre}) / sizeof({nombre}[0]);", ""]


def generar(v: dict) -> str:
    h = bytes.fromhex
    sal = [CABECERA.rstrip("\n"), ""]
    ev = v["ev2"]

    filas = []
    for i, x in enumerate(ev["autenticacion"]):
        campos = ("k", "rnd_a", "rnd_b", "e_rnd_b", "parte2", "respuesta", "ti", "ses_auth_enc", "ses_auth_mac")
        for c in campos:
            sal.append(bytes_c(f"AUT_{i}_{c.upper()}", h(x[c])))
        filas.append(f"  {{{cadena_c(x['fuente'])}, " + ", ".join(f"AUT_{i}_{c.upper()}" for c in campos) + "},")
    sal += ["", *tabla("Ev2Autenticacion", "EV2_AUTENTICACIONES", filas)]

    filas = []
    for i, x in enumerate(ev["comandos"]):
        for c in ("clave_enc", "clave_mac", "ti", "cabecera", "datos_claro", "datos_cifrados", "mac_comando"):
            sal.append(bytes_c(f"CMD_{i}_{c.upper()}", h(x[c])))
        p = f"CMD_{i}_"
        filas.append(f"  {{{cadena_c(x['fuente'])}, {p}CLAVE_ENC, {p}CLAVE_MAC, {p}TI, {x['cmd_ctr']}, "
                     f"0x{h(x['ins'])[0]:02X}, {p}CABECERA, {len(h(x['cabecera']))}, {p}DATOS_CLARO, "
                     f"{len(h(x['datos_claro']))}, {p}DATOS_CIFRADOS, {len(h(x['datos_cifrados']))}, {p}MAC_COMANDO}},")
    sal += ["", *tabla("Ev2Comando", "EV2_COMANDOS", filas)]

    filas = []
    for i, x in enumerate(ev["respuestas"]):
        for c in ("clave_enc", "clave_mac", "ti", "datos_claro", "datos_cifrados", "mac"):
            sal.append(bytes_c(f"RSP_{i}_{c.upper()}", h(x[c])))
        p = f"RSP_{i}_"
        filas.append(f"  {{{cadena_c(x['fuente'])}, {p}CLAVE_ENC, {p}CLAVE_MAC, {p}TI, {x['cmd_ctr']}, {x['codigo']}, "
                     f"{p}DATOS_CLARO, {len(h(x['datos_claro']))}, {p}DATOS_CIFRADOS, {len(h(x['datos_cifrados']))}, "
                     f"{p}MAC}},")
    sal += ["", *tabla("Ev2Respuesta", "EV2_RESPUESTAS", filas)]

    filas = []
    for i, x in enumerate(ev["relleno"]):
        sal += [bytes_c(f"REL_{i}_CLARO", h(x["claro"])), bytes_c(f"REL_{i}_RELLENO", h(x["relleno"]))]
        filas.append(f"  {{REL_{i}_CLARO, {len(h(x['claro']))}, REL_{i}_RELLENO, {len(h(x['relleno']))}}},")
    sal += ["", *tabla("Ev2Relleno", "EV2_RELLENOS", filas)]

    filas = []
    for i, x in enumerate(ev["truncado"]):
        sal += [bytes_c(f"TRU_{i}_CMAC", h(x["cmac"])), bytes_c(f"TRU_{i}_MAC", h(x["mac"]))]
        filas.append(f"  {{TRU_{i}_CMAC, TRU_{i}_MAC}},")
    sal += ["", *tabla("Ev2Truncado", "EV2_TRUNCADOS", filas)]

    filas = []
    for i, e in enumerate(v["escenarios"]):
        p = f"ESC_{i}_"
        sal += ["", f"// {i}: {e['nombre']}", bytes_c(p + "UID", h(e["uid"])), bytes_c(p + "K1", h(e["k1"])),
                bytes_c(p + "K2", h(e["k2"])), bytes_c(p + "RND_A", b"".join(h(r) for r in e["rnd_a"])),
                bytes_c(p + "AREA", h(e["area_inicial"]))]
        pasos = []
        for j, x in enumerate(e["pasos"]):
            sal += [bytes_c(f"{p}P{j}_DATOS", h(x.get("datos", ""))), bytes_c(f"{p}P{j}_RESULTADO", h(x.get("resultado", "")))]
            error = x.get("error")
            if error is not None and error not in ERRORES:
                raise ValueError(f"error desconocido: {error!r}")
            pasos.append(f"  {{{cadena_c(x['op'])}, {x.get('indice', -1)}, {p}P{j}_DATOS, {len(h(x.get('datos', '')))}, "
                         f"{p}P{j}_RESULTADO, {len(h(x.get('resultado', '')))}, "
                         f"{cadena_c(error) if error else 'nullptr'}, 0x{int(x.get('sw', '0'), 16):04X}}},")
        sal += tabla("Paso", p + "PASOS", pasos)[:-1]
        traza = []
        for j, t in enumerate(e["traza"]):
            sal += [bytes_c(f"{p}T{j}_APDU", h(t["apdu"])), bytes_c(f"{p}T{j}_RESPUESTA", h(t["respuesta"] or ""))]
            traza.append(f"  {{{p}T{j}_APDU, {len(h(t['apdu']))}, {'true' if t['respuesta'] is not None else 'false'}, "
                         f"{p}T{j}_RESPUESTA, {len(h(t['respuesta'] or ''))}}},")
        sal += tabla("Intercambio", p + "TRAZA", traza)[:-1]
        filas.append(f"  {{{cadena_c(e['nombre'])}, {cadena_c(e['descripcion'])}, {p}UID, {p}K1, {p}K2, {p}RND_A, "
                     f"{len(e['rnd_a'])}, {p}AREA, {p}PASOS, N_{p}PASOS, {p}TRAZA, N_{p}TRAZA}},")
    sal += ["", *tabla("Escenario", "ESCENARIOS", filas)]
    sal += ["}  // namespace vectores424", ""]
    return "\n".join(sal)


def main():
    parser = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    parser.add_argument("--entrada", type=Path, default=ENTRADA)
    parser.add_argument("--salida", type=Path, default=SALIDA)
    parser.add_argument("--comprobar", action="store_true", help="no escribe: falla si la salida no coincide")
    args = parser.parse_args()
    vectores = json.loads(args.entrada.read_text(encoding="utf-8"))
    texto = generar(vectores)
    if args.comprobar:
        if not args.salida.exists() or args.salida.read_text(encoding="utf-8") != texto:
            sys.exit(f"{args.salida} no coincide con {args.entrada}: vuelve a generarlo")
        print(f"{args.salida} coincide con {args.entrada}")
        return
    args.salida.parent.mkdir(parents=True, exist_ok=True)
    args.salida.write_text(texto, encoding="utf-8")
    print(f"{len(vectores['escenarios'])} escenarios en {args.salida}")


if __name__ == "__main__":
    main()
