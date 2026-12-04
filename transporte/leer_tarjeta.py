#!/usr/bin/env python3
"""
Lee una tarjeta emitida, verifica sus firmas y la compara con la base de datos.

    python3 leer_tarjeta.py
"""

import sys

import api_cliente
from api_cliente import ErrorAPI, SinConexion
from config import TARIFAS, formato_soles
from tarjeta import claves, formato
from tarjeta.base import ErrorTarjeta, TipoNoSoportado, esperar_tarjeta


class ErrorLectura(Exception):
    """No se pudo leer la tarjeta; el mensaje es el que se muestra al operador."""


def leer(t):
    """Lee y verifica una tarjeta ya conectada (el llamador la cierra). Devuelve un dict con
    uid, cabecera, estado (registros), contador, estado_texto, tarifa y precio.
    Lanza ErrorLectura si no es legible."""
    uid_hex = t.uid.hex().upper()
    try:
        if t.protegida():
            try:
                t.autenticar()
            except ErrorTarjeta:
                raise ErrorLectura(f"UID {uid_hex}: protegida con una contraseña que no es de este sistema")
        area = t.leer_area()
        try:
            contador = t.contador()
        except ErrorTarjeta:
            contador = None
        est = formato.decodificar(area, t.uid, claves.clave_firma(t.uid))
    except formato.ErrorFormato as e:
        raise ErrorLectura(f"UID {uid_hex}: {e}") from e
    except ErrorTarjeta as e:
        raise ErrorLectura(f"Error leyendo la tarjeta: {e}") from e
    cab = est.cabecera
    nombre_tarifa, precio = TARIFAS.get(cab.tarifa, (f"desconocida ({cab.tarifa})", 0))
    return {"uid": uid_hex, "cabecera": cab, "estado": est, "contador": contador,
            "estado_texto": formato.ESTADOS.get(cab.estado, cab.estado),
            "tarifa": nombre_tarifa, "precio": precio}


def lineas_tarjeta(datos):
    """Lo que hay grabado en la tarjeta, en líneas de texto."""
    cab, est, contador = datos["cabecera"], datos["estado"], datos["contador"]
    lineas = [f"UID:          {datos['uid']}",
              f"Estado:       {datos['estado_texto']}",
              f"Tarjeta n.º:  {cab.id_tarjeta}   Cuenta: {cab.id_cuenta}",
              f"Tarifa:       {datos['tarifa']} ({formato_soles(datos['precio'])})",
              f"Emitida:      {cab.emision}",
              f"Contador NFC: {contador if contador is not None else 'no disponible'}"]
    for i, r in enumerate(est.registros):
        marca = "<- vigente" if i == est.vigente else ""
        nombre = "AB"[i]
        if r is None:
            lineas.append(f"Registro {nombre}:   vacío o inválido")
        else:
            lineas.append(f"Registro {nombre}:   {formato_soles(r.saldo):>10}  op {r.operacion:<5} "
                          f"{r.fecha_hora.astimezone():%Y-%m-%d %H:%M:%S}  validador {r.validador:<4} "
                          f"recarga {r.recarga} {marca}")
    return lineas


def lineas_servidor(datos):
    """Compara la tarjeta con el servidor, en líneas de texto (los avisos empiezan por [!])."""
    cab, est, uid_hex = datos["cabecera"], datos["estado"], datos["uid"]
    try:
        info = api_cliente.llamar("GET", f"/api/tarjetas/{cab.id_tarjeta}/")
    except ErrorAPI as e:
        return [f"[!] El servidor no reconoce la tarjeta: {e}" if e.estado == 404
                else f"[!] Error del servidor: {e}"]
    except SinConexion as e:
        return [f"[!] Sin conexión con el servidor ({e}): solo se muestran los datos de la tarjeta"]
    cuenta = info["cuenta"]
    lineas = [f"Cliente:      {cuenta['nombre']} (DNI {cuenta['documento']})",
              f"En servidor:  tarjeta {info['estado']}, saldo de la cuenta {formato_soles(cuenta['saldo'])}"]
    if info["uid"] != uid_hex:
        lineas.append("[!] El UID no coincide con el registrado: posible clon")
    if info["estado"] != "activa":
        lineas.append(f"[!] La tarjeta está '{info['estado']}' en el sistema")
    for r in info["recargas_pendientes"]:
        if r["seq"] > est.registro.recarga:
            lineas.append(f"Pendiente:    recarga n.º {r['seq']} de {formato_soles(r['monto'])} "
                          f"({r['origen']}) — llegará a la tarjeta en el próximo viaje")
    if cuenta["saldo"] != est.registro.saldo:
        lineas.append("[!] El saldo de la tarjeta no coincide con el de la cuenta "
                      "(normal si hay viajes o recargas pendientes de sincronizar)")
    return lineas


def main():
    try:
        t = esperar_tarjeta()
    except TipoNoSoportado as e:
        sys.exit(f"UID {e.uid.hex().upper()}: {e}")
    try:
        datos = leer(t)
    except ErrorLectura as e:
        sys.exit(str(e))
    finally:
        t.cerrar()

    print("\n".join(lineas_tarjeta(datos)))
    print()
    print("\n".join(lineas_servidor(datos)))


if __name__ == "__main__":
    main()
