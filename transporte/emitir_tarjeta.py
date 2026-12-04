#!/usr/bin/env python3
"""
Emite (personaliza) una tarjeta NTAG215 para un cliente.

  Cliente nuevo:
    python3 emitir_tarjeta.py --nombre "Ana Quispe" --dni 71234567 --tarifa estudiante --saldo 10.00

  Tarjeta de reemplazo (robo/pérdida) para una cuenta existente; conserva el saldo
  y bloquea las tarjetas anteriores de esa cuenta:
    python3 emitir_tarjeta.py --cuenta 3

  --forzar  reescribe una tarjeta que ya estaba emitida por este sistema.

Pasos: comprueba la tarjeta -> reserva el n.º de tarjeta en el servidor ->
graba cabecera y saldo firmados -> activa contraseña y contador NFC -> verifica
releyendo -> confirma en el servidor (si algo falla, cancela la reserva).
Con --saldo, a continuación hace una recarga en punto con la misma tarjeta.
"""

import argparse
import sys
import urllib.parse
from datetime import date

import api_cliente
from comprobante import abrir_comprobante
from api_cliente import ErrorAPI, SinConexion
from config import TARIFA_POR_NOMBRE, TARIFAS, formato_soles, parsear_soles
from recargar import ErrorRecarga, recargar_tarjeta
from tarjeta import claves, formato
from tarjeta.base import (ErrorTarjeta, TarjetaAjena, TarjetaPersonalizable, TipoNoSoportado,
                          esperar_tarjeta)


def preparar_acceso(t: TarjetaPersonalizable, forzar: bool):
    """Comprueba que la tarjeta (TarjetaFisica y Personalizable) se puede emitir y
    deja la sesión autenticada si hace falta."""
    if not t.protegida():
        ya_emitida = t.leer_area()[:2] == formato.MARCA
    else:
        # Protegida: solo seguimos si es nuestra (responde con el PACK esperado)
        try:
            t.autenticar()
        except ErrorTarjeta:
            raise ErrorTarjeta("la tarjeta tiene una contraseña que no es de este sistema")
        ya_emitida = True

    if ya_emitida and not forzar:
        raise ErrorTarjeta("la tarjeta ya está emitida (usa --forzar para reemitirla)")

    if t.configuracion_bloqueada():
        raise ErrorTarjeta("la configuración de la tarjeta está bloqueada de forma permanente")


def verificar(t: TarjetaPersonalizable, area: bytes):
    """Relee la tarjeta en una sesión nueva, como lo haría un validador."""
    t.reiniciar_sesion()
    if not t.protegida():
        raise ErrorTarjeta("verificación: la protección por contraseña no quedó activa")
    try:
        t.autenticar()
    except TarjetaAjena:
        raise ErrorTarjeta("verificación: PACK incorrecto")
    leida = t.leer_area()
    if leida != area:
        raise ErrorTarjeta("verificación: los datos leídos no coinciden con los grabados")
    estado = formato.decodificar(leida, t.uid, claves.clave_firma(t.uid))
    return estado, t.contador()


def _dudoso(e):
    """El servidor pudo recibir y aplicar la petición aunque no llegó la respuesta."""
    return isinstance(e, SinConexion) or (isinstance(e, ErrorAPI) and e.estado >= 500)


def _pendientes_del_uid(cuenta, dni, uid_hex):
    """Tarjetas `pendiente` con este UID en la cuenta de la reserva dudosa."""
    if cuenta is not None:
        ruta = f"/api/cuentas/{cuenta}/"
    else:
        ruta = "/api/cuentas/?documento=" + urllib.parse.quote(dni, safe="")
    try:
        datos = api_cliente.llamar("GET", ruta)
    except ErrorAPI as e:
        if e.estado == 404:  # la cuenta no existe: la reserva no llegó a crear nada
            return []
        raise
    return [t["id"] for t in datos["tarjetas"]
            if t["uid"].upper() == uid_hex and t["estado"] == "pendiente"]


def limpiar_reserva_dudosa(cuenta, dni, uid_hex, avisar=print):
    """La reserva no obtuvo respuesta: busca en el servidor lo que haya podido crear y lo
    cancela. Si no se puede comprobar, avisa de cómo limpiarlo a mano."""
    donde = f"la cuenta {cuenta}" if cuenta is not None else f"el DNI {dni}"
    try:
        ids = _pendientes_del_uid(cuenta, dni, uid_hex)
        for id_tarjeta in ids:
            api_cliente.llamar("POST", f"/api/emisiones/{id_tarjeta}/cancelar/")
            avisar(f"[!] La reserva no obtuvo respuesta, pero el servidor la había creado: "
                   f"cancelada la tarjeta pendiente n.º {id_tarjeta} (UID {uid_hex})")
        if not ids:
            avisar(f"[!] La reserva no obtuvo respuesta; en el servidor no quedó ninguna "
                   f"tarjeta pendiente con UID {uid_hex} ({donde})")
    except (ErrorAPI, SinConexion) as e:
        avisar(f"[!] La reserva no obtuvo respuesta y no se pudo comprobar el servidor ({e}).")
        avisar(f"    Puede haber quedado una tarjeta pendiente con UID {uid_hex} ({donde}).")
        avisar("    Búscala en el admin/panel y cancélala con  POST /api/emisiones/<id>/cancelar/")


def cancelar_reserva(id_tarjeta, uid_hex, avisar=print):
    try:
        api_cliente.llamar("POST", f"/api/emisiones/{id_tarjeta}/cancelar/")
    except (ErrorAPI, SinConexion) as e:
        avisar(f"[!] No se pudo cancelar la reserva {id_tarjeta} en el servidor (UID {uid_hex}): {e}")
        avisar(f"    Comprueba su estado con  GET /api/tarjetas/{id_tarjeta}/  y, si sigue "
               f"pendiente, cancélala con  POST /api/emisiones/{id_tarjeta}/cancelar/")


def confirmar(id_tarjeta, contador, avisar=print):
    """Confirma la emisión. Si la respuesta no llega, consulta si el servidor la aplicó."""
    ruta = f"/api/emisiones/{id_tarjeta}/confirmar/"
    try:
        return api_cliente.llamar("POST", ruta, {"contador": contador})
    except (ErrorAPI, SinConexion) as e:
        if not _dudoso(e):
            raise
        try:
            estado = api_cliente.llamar("GET", f"/api/tarjetas/{id_tarjeta}/")["estado"]
        except (ErrorAPI, SinConexion):
            raise e from None  # no se sabe: el llamador intenta cancelar y avisa si no puede
        if estado != "activa":
            raise
        avisar("[!] La confirmación tardó demasiado, pero el servidor sí la aplicó: "
               "la tarjeta está activa.")
        avisar("    No se pueden mostrar las tarjetas anteriores bloqueadas ni el código de "
               "activación; consúltalos en el servidor.")
        return {"bloqueadas": []}


class ErrorEmision(Exception):
    """La tarjeta no se emitió; el mensaje dice por qué (la causa original va en __cause__)."""


def emitir(t: TarjetaPersonalizable, *, nombre=None, dni=None, tarifa=None, cuenta=None,
           forzar=False, avisar=print):
    """Reserva -> graba -> verifica -> confirma, con la tarjeta ya conectada (el llamador la
    cierra). Cliente nuevo: nombre, dni y tarifa (nombre de TARIFA_POR_NOMBRE); reemplazo:
    cuenta. Si algo falla cancela la reserva (o limpia la dudosa) y lanza ErrorEmision.
    Devuelve un dict con uid, reserva, cabecera, estado, contador y confirmacion."""
    uid_hex = t.uid.hex().upper()
    reserva = None
    reserva_enviada = False
    try:
        preparar_acceso(t, forzar)

        # 1) Reserva en el servidor: crea la cuenta si es nueva y asigna n.º de tarjeta
        peticion = {"uid": uid_hex}
        if cuenta is not None:
            peticion["cuenta"] = cuenta
        else:
            peticion.update(nombre=nombre, documento=dni, tarifa=TARIFA_POR_NOMBRE[tarifa])
        reserva_enviada = True
        reserva = api_cliente.llamar("POST", "/api/emisiones/", peticion)

        # 2) Grabar con el saldo real de la cuenta, que ya incluye todas sus recargas
        #    (también las remotas que no llegaron a la tarjeta anterior)
        cab = formato.Cabecera(reserva["tarjeta"], reserva["cuenta"]["id"], reserva["tarifa"],
                               date.today())
        area = formato.codificar_emision(cab, reserva["saldo"], t.uid,
                                         claves.clave_firma(t.uid), reserva["recarga_inicial"])
        avisar("Grabando...")
        t.personalizar(area)
        estado, contador = verificar(t, area)

        # 3) Confirmar: activa la tarjeta y bloquea las anteriores de la cuenta
        confirmacion = confirmar(reserva["tarjeta"], contador, avisar)
    except (ErrorTarjeta, formato.ErrorFormato, ErrorAPI, SinConexion) as e:
        if reserva is not None:
            cancelar_reserva(reserva["tarjeta"], uid_hex, avisar)
        elif reserva_enviada and _dudoso(e):
            limpiar_reserva_dudosa(cuenta, dni, uid_hex, avisar)
        raise ErrorEmision(str(e)) from e
    return {"uid": uid_hex, "reserva": reserva, "cabecera": cab, "estado": estado,
            "contador": contador, "confirmacion": confirmacion}


def lineas_resultado(r):
    """Resumen de una emisión (lo que devuelve emitir()) en líneas de texto."""
    reserva, cab, estado = r["reserva"], r["cabecera"], r["estado"]
    confirmacion, cuenta = r["confirmacion"], r["reserva"]["cuenta"]
    nombre_tarifa, precio = TARIFAS.get(cab.tarifa, (cuenta["tarifa_nombre"], 0))
    lineas = ["[OK] Tarjeta emitida y verificada",
              f"  Cliente:     {cuenta['nombre']} (DNI {cuenta['documento']}) — cuenta {cuenta['id']}",
              f"  Tarjeta:     n.º {reserva['tarjeta']}, UID {r['uid']}"]
    if confirmacion.get("numero_impreso"):
        lineas.append(f"  Número:      {confirmacion['numero_impreso']}")
    lineas += [f"  Tarifa:      {nombre_tarifa} ({formato_soles(precio)} por viaje)",
               f"  Saldo:       {formato_soles(estado.registro.saldo)}",
               f"  Contador:    {r['contador']}"]
    for ant in confirmacion["bloqueadas"]:
        lineas.append(f"  Bloqueada:   tarjeta anterior n.º {ant['id']} (UID {ant['uid']})")
    for solicitud_id in confirmacion.get("reposiciones_entregadas", []):
        lineas.append(f"  Reposición:  solicitud n.º {solicitud_id} entregada")
    return lineas


def abrir_comprobante_de(id_tarjeta, codigo):
    """Pide el comprobante de activación y lo abre en el navegador (bloquea hasta 30 s).
    Devuelve False si el navegador no lo abrió; lanza ErrorAPI, SinConexion u OSError."""
    html = api_cliente.llamar_html("POST", f"/api/tarjetas/{id_tarjeta}/comprobante/",
                                   {"codigo": codigo})
    return abrir_comprobante(html)


def main():
    p = argparse.ArgumentParser(description="Emite una tarjeta de transporte (NTAG215)")
    p.add_argument("--nombre")
    p.add_argument("--dni", help="documento de identidad")
    p.add_argument("--tarifa", choices=sorted(TARIFA_POR_NOMBRE))
    p.add_argument("--saldo", default="0", help="recarga inicial en soles, p. ej. 10.50")
    p.add_argument("--cuenta", type=int, help="emitir tarjeta de reemplazo para esta cuenta")
    p.add_argument("--forzar", action="store_true", help="reemitir una tarjeta ya emitida")
    p.add_argument("--sin-comprobante", action="store_true", help="no abrir la hoja de activación")
    args = p.parse_args()

    if args.cuenta is None and not (args.nombre and args.dni and args.tarifa):
        p.error("indica --cuenta, o bien --nombre, --dni y --tarifa para un cliente nuevo")
    if args.cuenta is not None and (args.nombre or args.dni or args.tarifa or args.saldo != "0"):
        p.error("con --cuenta no se indican datos del cliente ni saldo (la recarga va aparte)")
    try:
        recarga = parsear_soles(args.saldo)
    except ValueError as e:
        p.error(str(e))

    try:
        t = esperar_tarjeta()
    except TipoNoSoportado as e:
        print(f"Tarjeta detectada: UID {e.uid.hex().upper()}")
        sys.exit(f"[X] No se emitió la tarjeta: {e}")
    uid_hex = t.uid.hex().upper()
    print(f"Tarjeta detectada: UID {uid_hex}")
    try:
        r = emitir(t, nombre=args.nombre, dni=args.dni, tarifa=args.tarifa, cuenta=args.cuenta,
                   forzar=args.forzar)
    except ErrorEmision as e:
        t.cerrar()
        sys.exit(f"[X] No se emitió la tarjeta: {e}")

    reserva, confirmacion = r["reserva"], r["confirmacion"]
    print()
    print("\n".join(lineas_resultado(r)))

    # La recarga va antes del comprobante: abrir el navegador tarda y la tarjeta se queda esperando (#271)
    if recarga:
        try:
            _, saldo, _, _ = recargar_tarjeta(t, recarga)
            print(f"  Recarga:     {formato_soles(recarga)} -> saldo {formato_soles(saldo)}")
        except (ErrorRecarga, ErrorTarjeta, SinConexion) as e:
            print(f"[!] La tarjeta quedó emitida, pero la recarga inicial falló: {e}")
            abonada = e.abonada if isinstance(e, ErrorRecarga) else False
            if abonada is None:
                print("    Repítela antes de 15 minutos con la tarjeta en el lector (no se abonará "
                      "dos veces):  python3 recargar.py --monto " + args.saldo)
            elif not abonada:
                print("    Repítela con:  python3 recargar.py --monto " + args.saldo)

    codigo = confirmacion.get("codigo_activacion")
    if codigo:
        print(f"  Activación:  {codigo} (vence {confirmacion['codigo_expira']})")
        if not args.sin_comprobante:
            try:
                if not abrir_comprobante_de(reserva["tarjeta"], codigo):
                    print("[!] El navegador no abrió el comprobante; conserva el código mostrado arriba.")
            except (ErrorAPI, SinConexion, OSError) as e:
                print(f"[!] La tarjeta está emitida, pero no se pudo abrir el comprobante: {e}")

    t.cerrar()


if __name__ == "__main__":
    main()
