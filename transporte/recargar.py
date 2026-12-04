#!/usr/bin/env python3
"""
Recarga de saldo. El servidor abona el monto a la cuenta al instante (es la
fuente de verdad); la tarjeta lo recibe cuando pasa por un lector.

  Remota (Yape, web...), sin tarjeta: llega a la tarjeta en su próximo viaje
    python3 recargar.py --dni 71988729 --monto 5.00 --origen yape

  En punto de recarga, con la tarjeta en el lector: se graba al momento
    python3 recargar.py --monto 5.00

  Solo grabar en la tarjeta las recargas pendientes (p. ej. si se retiró antes de tiempo)
    python3 recargar.py --aplicar

Si el servidor no responde o la grabación falla, repetir el mismo comando con la tarjeta tal
cual es seguro durante 15 minutos: la recarga lleva una clave sacada del estado de la tarjeta
y del monto, y el servidor no abona dos veces la misma (#271).
"""

import argparse
import hashlib
import sys
from datetime import datetime, timezone

import api_cliente
from api_cliente import ErrorAPI, SinConexion
from config import PUNTO_RECARGA, formato_soles, parsear_soles
from tarjeta import claves, formato
from tarjeta.base import ErrorTarjeta, TarjetaFisica, TipoNoSoportado, esperar_tarjeta


class ErrorRecarga(Exception):
    """`abonada`: True si la recarga quedó abonada en la cuenta (falta grabarla: --aplicar),
    False si no se registró, None si no se sabe (el servidor no respondió)."""

    def __init__(self, mensaje, abonada=False):
        super().__init__(mensaje)
        self.abonada = abonada


NO_VALIDA = "tarjeta no válida o no emitida por este sistema"
PENDIENTE = ("La recarga ya está abonada en la cuenta: se grabará en el próximo viaje o con  "
             "python3 recargar.py --aplicar  (no la repitas con --monto)")


def clave_recarga(uid: bytes, registro, monto: int) -> str:
    """Igual en cada reintento mientras la tarjeta no cambie (la grabación falló o no llegó la
    respuesta): el servidor la usa para no abonar dos veces. Al grabarse, la operación sube y la
    siguiente recarga lleva otra clave."""
    datos = f"{uid.hex().upper()}|{registro.operacion}|{registro.recarga}|{monto}".encode()
    return hashlib.sha256(datos).hexdigest()[:32]


def _grabar(t, ranura, datos):
    """Graba el registro y, si falla con la tarjeta aún en el lector, la vuelve a activar y lo
    intenta una vez más (es la ranura libre: la vigente no se toca). Lanza ErrorRecarga con la
    causa real: solo dice que se retiró si la tarjeta ya no está."""
    try:
        # La autenticación de antes no sirve: mientras se esperaba al servidor, el ACR122U (o pcscd) volvió a
        # seleccionar la tarjeta y la perdió (medido: pasa a los 2 s sin hablarle). Sin esto la escritura se rechaza
        # con la tarjeta quieta en el lector cada vez que el servidor tarda (#240).
        t.autenticar()
        t.escribir_registro(ranura, datos)
        return
    except ErrorTarjeta as e:
        primer_error = e
    reiniciar = getattr(t, "reiniciar_sesion", None)
    try:
        if reiniciar is None:
            raise primer_error
        reiniciar()
    except ErrorTarjeta:
        raise ErrorRecarga(f"la tarjeta se retiró antes de terminar. {PENDIENTE}",
                           abonada=True) from primer_error
    try:
        t.autenticar()
        t.escribir_registro(ranura, datos)
    except ErrorTarjeta as e:
        raise ErrorRecarga(f"no se pudo grabar en la tarjeta ({primer_error}; al reintentar: {e}). "
                           f"{PENDIENTE}", abonada=True) from e


def recargar_tarjeta(t: TarjetaFisica, monto: int, avisar=None):
    """Recarga en punto con la tarjeta ya conectada. Pide al servidor la recarga
    (y las remotas pendientes), graba el nuevo saldo y confirma la entrega.
    Devuelve (saldo anterior, saldo nuevo, abonado, datos de la cuenta).
    Los avisos van a `avisar` (por omisión, print)."""
    avisar = avisar or print
    try:
        t.autenticar()
    except ErrorTarjeta:
        raise ErrorRecarga(NO_VALIDA)
    clave = claves.clave_firma(t.uid)
    try:
        est = formato.decodificar(t.leer_area(), t.uid, clave)
    except formato.ErrorFormato as e:
        raise ErrorRecarga(str(e))
    contador = t.contador()
    cab, reg = est.cabecera, est.registro
    if cab.estado != formato.ACTIVA:
        raise ErrorRecarga("la tarjeta está bloqueada: no se recarga")

    # El servidor registra la recarga antes de tocar la tarjeta (el dinero ya se
    # cobró). Si la grabación falla, la recarga no se pierde: queda pendiente.
    peticion = {"tarjeta": cab.id_tarjeta, "uid": t.uid.hex().upper(), "monto": monto,
                "recarga_en_tarjeta": reg.recarga}
    if monto:
        peticion["clave"] = clave_recarga(t.uid, reg, monto)
    try:
        resp = api_cliente.llamar("POST", "/api/recargas/", peticion)
    except ErrorAPI as e:
        raise ErrorRecarga(str(e))
    except SinConexion as e:
        if not monto:
            raise
        raise ErrorRecarga(f"el servidor no respondió ({e}): no se sabe si registró la recarga",
                           abonada=None) from e
    if resp.get("repetida"):
        avisar("[i] Esta recarga ya estaba registrada (reintento): no se abona otra vez.")
    abono, hasta = resp["abono"], resp["hasta_seq"]
    if not abono:
        return reg.saldo, reg.saldo, 0, resp["cuenta"]

    nuevo = formato.Registro(reg.saldo + abono, reg.operacion + 1,
                             datetime.now(timezone.utc).replace(microsecond=0),
                             PUNTO_RECARGA, hasta)
    _grabar(t, est.ranura_libre, nuevo.a_bytes(t.uid, clave, cab))

    try:
        api_cliente.llamar("POST", "/api/recargas/entregas/", {
            "tarjeta": cab.id_tarjeta, "hasta_seq": hasta, "operacion": nuevo.operacion,
            "contador": contador, "recarga": resp["recarga"]["id"] if resp["recarga"] else None})
    except (ErrorAPI, SinConexion) as e:
        # La tarjeta ya tiene el saldo; el servidor lo sabrá con el próximo viaje
        avisar(f"[!] No se pudo confirmar la entrega al servidor ({e}); se confirmará sola "
               "en el próximo viaje.")
    return reg.saldo, nuevo.saldo, abono, resp["cuenta"]


def recarga_remota(dni, monto, origen):
    try:
        resp = api_cliente.llamar("POST", "/api/recargas/",
                                  {"documento": dni, "monto": monto, "origen": origen})
    except ErrorAPI as e:
        sys.exit(f"[X] Recarga rechazada: {e}")
    cuenta, rec = resp["cuenta"], resp["recarga"]
    print(f"[OK] Recarga n.º {rec['seq']} de {formato_soles(monto)} ({origen}) para "
          f"{cuenta['nombre']}")
    print(f"  Saldo de la cuenta: {formato_soles(cuenta['saldo'])}")
    if resp["tiene_tarjeta_activa"]:
        print("  Llegará a la tarjeta en su próximo viaje (los buses la reciben al sincronizar).")
    else:
        print("  [!] El cliente no tiene tarjeta activa: se cargará en la próxima que se le emita.")


def main():
    p = argparse.ArgumentParser(description="Recarga de saldo")
    p.add_argument("--monto", help="monto en soles, p. ej. 5.00")
    p.add_argument("--dni", help="recarga remota (sin tarjeta) para este cliente")
    p.add_argument("--origen", default="yape", help="origen de la recarga remota (yape, web...)")
    p.add_argument("--aplicar", action="store_true",
                   help="solo grabar en la tarjeta las recargas pendientes")
    args = p.parse_args()

    if args.aplicar and (args.monto or args.dni):
        p.error("--aplicar no lleva monto ni DNI")
    monto = 0
    if not args.aplicar:
        if not args.monto:
            p.error("indica --monto (o --aplicar)")
        try:
            monto = parsear_soles(args.monto)
        except ValueError as e:
            p.error(str(e))

    try:
        if args.dni:
            recarga_remota(args.dni, monto, args.origen)
            return
        with esperar_tarjeta() as t:
            antes, despues, abono, cuenta = recargar_tarjeta(t, monto)
    except TipoNoSoportado:
        sys.exit(f"[X] {NO_VALIDA}")
    except SinConexion as e:
        sys.exit(f"[X] Sin conexión con el servidor ({e}): no se puede recargar ahora")
    except ErrorRecarga as e:
        if e.abonada is None:
            sys.exit(f"[X] {e}.\n    Repite el mismo comando con la tarjeta en el lector antes de 15 "
                     "minutos: si ya estaba registrada, no se abonará otra vez.")
        sys.exit(f"[X] {e}")
    except ErrorTarjeta as e:
        sys.exit(f"[X] {e}")

    if not abono:
        print(f"No hay recargas pendientes. Saldo en tarjeta: {formato_soles(antes)}")
        return
    print(f"[OK] Recarga grabada en la tarjeta de {cuenta['nombre']}")
    if monto and abono != monto:
        print(f"  Incluye recargas remotas pendientes: {formato_soles(abono - monto)}")
    print(f"  Abonado:            {formato_soles(abono)}")
    print(f"  Saldo en tarjeta:   {formato_soles(antes)} -> {formato_soles(despues)}")
    print(f"  Saldo de la cuenta: {formato_soles(cuenta['saldo'])}")


if __name__ == "__main__":
    main()
