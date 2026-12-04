#!/usr/bin/env python3
"""
Programa de atención con ventana (Tkinter): emitir, reemplazar, recargar y leer tarjetas con
el lector ACR122U del PC de atención, sin usar la terminal.

    python3 atencion.py

Usa la misma lógica que emitir_tarjeta.py, recargar.py y leer_tarjeta.py. El lector y la red
trabajan en un hilo aparte; la ventana solo recibe mensajes por una cola.
"""

import queue
import threading
import urllib.parse
import tkinter as tk
from dataclasses import dataclass, field
from tkinter import messagebox, ttk

import api_cliente
import config
import emitir_tarjeta
import leer_tarjeta
from api_cliente import ErrorAPI, SinConexion
from config import TARIFA_POR_NOMBRE, formato_soles, parsear_soles
from recargar import ErrorRecarga, recargar_tarjeta
from tarjeta.base import ErrorTarjeta, TipoNoSoportado, esperar_tarjeta

ESPERA_LECTOR = 0.5  # segundos entre comprobaciones de si se pulsó Cancelar


# --- Comprobaciones y validación del formulario (sin ventana) -----------------------------------

def comprobar_entorno():
    """Lista de problemas que impiden operar (vacía si todo está en orden). La clave maestra se
    comprueba aquí porque claves.clave_maestra() crearía una nueva si faltara, y las tarjetas
    emitidas con ella serían rechazadas por los validadores."""
    errores = []
    ruta = config.RUTA_CLAVE_MAESTRA
    if not ruta.exists():
        errores.append(f"Falta la clave maestra ({ruta}). Cópiala desde la copia de seguridad: "
                       "sin ella las tarjetas que se emitan no las aceptarán los validadores.")
    elif ruta.stat().st_size != 32:
        errores.append(f"La clave maestra ({ruta}) no tiene 32 bytes: el archivo está dañado.")
    try:
        conf = api_cliente._conf()
        if not conf.get("url") or not conf.get("token_operador"):
            errores.append(f"{api_cliente.RUTA_CONF} no tiene \"url\" y \"token_operador\".")
    except SystemExit as e:  # falta api.json
        errores.append(str(e.code))
    except (ValueError, OSError, AttributeError) as e:
        errores.append(f"No se pudo leer {api_cliente.RUTA_CONF}: {e}")
    return errores


def validar_emision(nombre, dni, tarifa, saldo):
    """Datos del formulario de cliente nuevo -> dict listo para emitir. ValueError con un
    mensaje claro si algo falta o está mal."""
    nombre, dni = nombre.strip(), dni.strip()
    if not nombre:
        raise ValueError("Escribe el nombre del titular.")
    if not dni:
        raise ValueError("Escribe el DNI.")
    if tarifa not in TARIFA_POR_NOMBRE:
        raise ValueError("Elige una tarifa.")
    recarga = parsear_soles(saldo) if saldo.strip() else 0
    return {"nombre": nombre, "dni": dni, "tarifa": tarifa, "recarga": recarga}


def validar_busqueda(modo, texto):
    """('dni' | 'cuenta', texto) -> (modo, valor). ValueError si no sirve."""
    texto = texto.strip()
    if not texto:
        raise ValueError("Escribe el DNI o el n.º de cuenta.")
    if modo == "cuenta":
        if not texto.isdigit() or int(texto) < 1:
            raise ValueError("El n.º de cuenta debe ser un número entero positivo.")
        return "cuenta", int(texto)
    return "dni", texto


def validar_monto(texto):
    """Monto de la recarga en céntimos (mayor que cero). ValueError si no sirve."""
    monto = parsear_soles(texto)
    if monto <= 0:
        raise ValueError("El monto debe ser mayor que cero.")
    return monto


def mensaje_emision(e):
    """El error de emitir_tarjeta, sin referirse a opciones de la terminal."""
    return str(e).replace("(usa --forzar para reemitirla)",
                          "(marca «Reemitir tarjeta ya emitida» si quieres sobrescribirla)")


def mensaje_de_error(e):
    """Texto para el operador de los errores de lector, tarjeta y servidor."""
    if isinstance(e, TipoNoSoportado):
        return f"UID {e.uid.hex().upper()}: {e}"
    if isinstance(e, ErrorTarjeta):
        return str(e)
    if isinstance(e, ErrorAPI):
        return f"El servidor rechazó la operación: {e}"
    if isinstance(e, SinConexion):
        return f"Sin conexión con el servidor ({e})"
    return str(e)


def consejo_recarga(e, repetir="repite la misma recarga"):
    """Qué hacer tras un fallo de recarga, igual que lo dice la terminal. Nunca sugiere repetir
    algo que se abonaría dos veces: `abonada` True (ya está abonada) no lleva consejo propio
    porque el mensaje del error ya lo explica; None (no se sabe) se puede repetir sin riesgo
    porque el servidor no abona dos veces la misma recarga durante 15 minutos."""
    abonada = e.abonada if isinstance(e, ErrorRecarga) else False
    if abonada is None:
        return (f"{repetir[0].upper() + repetir[1:]} con la tarjeta en el lector antes de 15 minutos: si el "
                "servidor ya la tenía registrada, no se abonará otra vez.")
    if not abonada:
        return f"No se abonó nada: {repetir} si quieres."
    return ""


def lineas_recarga(antes, despues, abono, cuenta, monto):
    """Resultado de una recarga en punto, como lo imprime recargar.py."""
    if not abono:
        return [f"No hay recargas pendientes. Saldo en tarjeta: {formato_soles(antes)}"]
    lineas = [f"[OK] Recarga grabada en la tarjeta de {cuenta['nombre']}"]
    if monto and abono != monto:
        lineas.append(f"  Incluye recargas remotas pendientes: {formato_soles(abono - monto)}")
    lineas += [f"  Abonado:            {formato_soles(abono)}",
               f"  Saldo en tarjeta:   {formato_soles(antes)} -> {formato_soles(despues)}",
               f"  Saldo de la cuenta: {formato_soles(cuenta['saldo'])}"]
    return lineas


def lineas_cuenta(cuenta):
    """Titular, saldo y tarjetas de una cuenta del servidor."""
    lineas = [f"Titular:  {cuenta.get('nombre', '?')} (DNI {cuenta.get('documento', '?')})",
              f"Cuenta:   n.º {cuenta.get('id', '?')}"]
    if "saldo" in cuenta:
        lineas.append(f"Saldo:    {formato_soles(cuenta['saldo'])}")
    tarjetas = cuenta.get("tarjetas", [])
    lineas.append("Tarjetas: " + ("ninguna" if not tarjetas else ""))
    lineas += [f"  n.º {t['id']}  UID {t['uid']}  {t['estado']}" for t in tarjetas]
    return lineas


# --- Trabajador: lector y red en un hilo aparte ------------------------------------------------

class Cancelado(Exception):
    """El operador pulsó Cancelar mientras se esperaba la tarjeta."""


class Fallo(Exception):
    """La operación no se hizo; el mensaje se muestra al operador."""


@dataclass
class Resultado:
    lineas: list
    aviso: bool = False   # terminó, pero con algo que el operador debe atender
    datos: dict | None = None
    limpiar: str | None = None  # formulario que se vacía al terminar bien: "emitir", "reemplazo", "recarga"


@dataclass
class Trabajador:
    """Ejecuta una operación a la vez en un hilo y avisa a la ventana por `cola` con tuplas:
    ("estado", texto), ("log", texto), ("critico",) cuando ya no se puede cancelar,
    ("fin", Resultado), ("error", texto) y ("cancelado",)."""
    cola: queue.Queue
    esperar: object = esperar_tarjeta
    comprobante: object = emitir_tarjeta.abrir_comprobante_de
    cancelar: threading.Event = field(default_factory=threading.Event)
    hilo: threading.Thread | None = None

    def ocupado(self):
        return self.hilo is not None and self.hilo.is_alive()

    def lanzar(self, funcion, *args):
        if self.ocupado():
            raise RuntimeError("ya hay una operación en curso")
        self.cancelar.clear()
        self.hilo = threading.Thread(target=self._ejecutar, args=(funcion, args), daemon=True)
        self.hilo.start()

    def _ejecutar(self, funcion, args):
        try:
            self.cola.put(("fin", funcion(*args)))
        except Cancelado:
            self.cola.put(("cancelado",))
        except Fallo as e:
            self.cola.put(("error", str(e)))
        except (ErrorTarjeta, ErrorAPI, SinConexion) as e:
            self.cola.put(("error", mensaje_de_error(e)))
        except Exception as e:  # que un fallo imprevisto no deje la ventana bloqueada
            self.cola.put(("error", f"Error inesperado: {e!r}"))

    def estado(self, texto):
        self.cola.put(("estado", texto))

    def log(self, texto):
        self.cola.put(("log", texto))

    def _con_tarjeta(self, usar):
        """Espera la tarjeta (se puede cancelar), la pasa a `usar` y la cierra siempre."""
        self.estado("Acerque la tarjeta al lector...")
        while True:
            if self.cancelar.is_set():
                raise Cancelado()
            t = self.esperar(mensaje="", timeout=ESPERA_LECTOR)
            if t is not None:
                break
        self.cola.put(("critico",))
        try:
            self.log(f"Tarjeta detectada: UID {t.uid.hex().upper()}")
            return usar(t)
        finally:
            t.cerrar()

    # --- Operaciones ---------------------------------------------------------------------------

    def emitir(self, *, nombre=None, dni=None, tarifa=None, cuenta=None, recarga=0, forzar=False,
               abrir_comprobante=True):
        """Cliente nuevo (nombre, dni, tarifa, recarga) o reemplazo (cuenta)."""
        def usar(t):
            self.estado("Emitiendo la tarjeta, no la retire...")
            try:
                r = emitir_tarjeta.emitir(t, nombre=nombre, dni=dni, tarifa=tarifa, cuenta=cuenta,
                                          forzar=forzar, avisar=self.log)
            except emitir_tarjeta.ErrorEmision as e:
                raise Fallo(f"No se emitió la tarjeta: {mensaje_emision(e)}") from e
            lineas = emitir_tarjeta.lineas_resultado(r)
            aviso = False
            if recarga:  # antes del comprobante: abrir el navegador tarda (#271)
                self.estado("Aplicando la recarga inicial...")
                try:
                    _, saldo, _, _ = recargar_tarjeta(t, recarga, avisar=self.log)
                    lineas.append(f"  Recarga:     {formato_soles(recarga)} -> saldo {formato_soles(saldo)}")
                except (ErrorRecarga, ErrorTarjeta, SinConexion) as e:
                    aviso = True
                    lineas.append(f"[!] La tarjeta quedó emitida, pero la recarga inicial falló: {e}")
                    consejo = consejo_recarga(e, "repite la recarga desde la pestaña Recarga")
                    if consejo:
                        lineas.append("    " + consejo)
            codigo = r["confirmacion"].get("codigo_activacion")
            if codigo:
                lineas.append(f"  Activación:  {codigo} (vence {r['confirmacion']['codigo_expira']})")
                if abrir_comprobante:
                    threading.Thread(target=self._comprobante, args=(r["reserva"]["tarjeta"], codigo),
                                     daemon=True).start()
            lineas.append("Ya puede retirar la tarjeta del lector.")
            return Resultado(lineas, aviso=aviso, limpiar="emitir" if cuenta is None else "reemplazo")
        return self._con_tarjeta(usar)

    def _comprobante(self, id_tarjeta, codigo):
        """Aparte, porque abrir_comprobante espera hasta 30 s a que el navegador lo pida."""
        try:
            if not self.comprobante(id_tarjeta, codigo):
                self.log("[!] El navegador no abrió el comprobante; conserva el código de activación.")
        except (ErrorAPI, SinConexion, OSError) as e:
            self.log(f"[!] La tarjeta está emitida, pero no se pudo abrir el comprobante: {e}")

    def recargar(self, monto):
        def usar(t):
            self.estado("Recargando, no retire la tarjeta...")
            try:
                antes, despues, abono, cuenta = recargar_tarjeta(t, monto, avisar=self.log)
            except ErrorRecarga as e:
                consejo = consejo_recarga(e)
                raise Fallo(f"{e}.\n{consejo}" if consejo else str(e)) from e
            lineas = lineas_recarga(antes, despues, abono, cuenta, monto)
            lineas.append("Ya puede retirar la tarjeta del lector.")
            return Resultado(lineas, limpiar="recarga")
        return self._con_tarjeta(usar)

    def leer(self):
        def usar(t):
            self.estado("Leyendo la tarjeta, no la retire...")
            try:
                datos = leer_tarjeta.leer(t)
            except leer_tarjeta.ErrorLectura as e:
                raise Fallo(str(e)) from e
            lineas = leer_tarjeta.lineas_tarjeta(datos)
            self.estado("Consultando al servidor...")
            return Resultado(lineas + [""] + leer_tarjeta.lineas_servidor(datos))
        return self._con_tarjeta(usar)

    def buscar_cuenta(self, modo, valor):
        self.estado("Buscando la cuenta...")
        if modo == "cuenta":
            ruta = f"/api/cuentas/{valor}/"
        else:
            ruta = "/api/cuentas/?documento=" + urllib.parse.quote(valor, safe="")
        try:
            cuenta = api_cliente.llamar("GET", ruta)
        except ErrorAPI as e:
            if e.estado == 404:
                raise Fallo("No existe esa cuenta.") from e
            raise
        return Resultado(lineas_cuenta(cuenta), datos=cuenta)


# --- Ventana -------------------------------------------------------------------------------------

class Ventana:
    def __init__(self, raiz):
        self.raiz = raiz
        raiz.title("Atención al cliente - Transporte")
        raiz.minsize(640, 560)
        self.cola = queue.Queue()
        self.trabajador = Trabajador(self.cola)
        self.errores = comprobar_entorno()
        self.botones = []
        self.cuenta = None  # cuenta encontrada en la pestaña de reemplazo

        self.pestanas = ttk.Notebook(raiz)
        self.pestanas.pack(fill="x", padx=8, pady=8)
        self._pestana_emitir()
        self._pestana_reemplazo()
        self._pestana_recarga()
        self._pestana_leer()

        marco = ttk.Frame(raiz)
        marco.pack(fill="both", expand=True, padx=8, pady=(0, 8))
        barra = ttk.Frame(marco)
        barra.pack(fill="x")
        self.estado = tk.StringVar(value="Listo")
        ttk.Label(barra, textvariable=self.estado, font=("TkDefaultFont", 11, "bold")).pack(side="left")
        ttk.Button(barra, text="Limpiar", command=self._limpiar).pack(side="right")
        self.btn_cancelar = ttk.Button(barra, text="Cancelar", command=self.trabajador.cancelar.set,
                                       state="disabled")
        self.btn_cancelar.pack(side="right", padx=4)
        self.texto = tk.Text(marco, height=14, state="disabled", wrap="word", font="TkFixedFont")
        desplazar = ttk.Scrollbar(marco, command=self.texto.yview)
        self.texto.configure(yscrollcommand=desplazar.set)
        desplazar.pack(side="right", fill="y")
        self.texto.pack(fill="both", expand=True, pady=(6, 0))
        self.texto.tag_configure("ok", foreground="#176b1a")
        self.texto.tag_configure("error", foreground="#b00020")
        self.texto.tag_configure("aviso", foreground="#9a5b00")
        self.texto.tag_configure("log", foreground="#555555")

        raiz.protocol("WM_DELETE_WINDOW", self._cerrar)
        if self.errores:
            self.estado.set("No se puede operar")
            for e in self.errores:
                self._escribir(e, "error")
            self._habilitar(False)
            raiz.after(100, lambda: messagebox.showerror(
                "No se puede operar", "\n\n".join(self.errores)))
        raiz.after(100, self._sondear)

    # --- Construcción de pestañas ---

    def _boton(self, padre, texto, comando):
        b = ttk.Button(padre, text=texto, command=comando)
        self.botones.append(b)
        return b

    def _campo(self, padre, fila, etiqueta, variable=None, ancho=32):
        ttk.Label(padre, text=etiqueta).grid(row=fila, column=0, sticky="w", pady=3)
        entrada = ttk.Entry(padre, textvariable=variable, width=ancho)
        entrada.grid(row=fila, column=1, sticky="w", pady=3)
        return entrada

    def _pestana_emitir(self):
        f = ttk.Frame(self.pestanas, padding=10)
        self.pestanas.add(f, text="Emitir tarjeta")
        self.v_nombre, self.v_dni = tk.StringVar(), tk.StringVar()
        self.v_tarifa, self.v_saldo = tk.StringVar(value="general"), tk.StringVar()
        self.v_forzar, self.v_comprobante = tk.BooleanVar(), tk.BooleanVar(value=True)
        self._campo(f, 0, "Nombre:", self.v_nombre)
        self._campo(f, 1, "DNI:", self.v_dni, 16)
        ttk.Label(f, text="Tarifa:").grid(row=2, column=0, sticky="w", pady=3)
        ttk.Combobox(f, textvariable=self.v_tarifa, values=sorted(TARIFA_POR_NOMBRE),
                     state="readonly", width=14).grid(row=2, column=1, sticky="w", pady=3)
        self._campo(f, 3, "Saldo inicial (S/):", self.v_saldo, 10)
        ttk.Checkbutton(f, text="Reemitir tarjeta ya emitida", variable=self.v_forzar
                        ).grid(row=4, column=0, columnspan=2, sticky="w")
        ttk.Checkbutton(f, text="Abrir comprobante", variable=self.v_comprobante
                        ).grid(row=5, column=0, columnspan=2, sticky="w")
        self._boton(f, "Emitir", self._emitir).grid(row=6, column=1, sticky="w", pady=(8, 0))

    def _pestana_reemplazo(self):
        f = ttk.Frame(self.pestanas, padding=10)
        self.pestanas.add(f, text="Tarjeta de reemplazo")
        self.v_modo, self.v_buscar = tk.StringVar(value="dni"), tk.StringVar()
        self.v_forzar_reemplazo = tk.BooleanVar()
        ttk.Radiobutton(f, text="DNI", variable=self.v_modo, value="dni").grid(row=0, column=0, sticky="w")
        ttk.Radiobutton(f, text="N.º de cuenta", variable=self.v_modo, value="cuenta"
                        ).grid(row=0, column=1, sticky="w")
        entrada = ttk.Entry(f, textvariable=self.v_buscar, width=20)
        entrada.grid(row=1, column=0, columnspan=2, sticky="w", pady=3)
        entrada.bind("<Return>", lambda _: self._buscar())
        self._boton(f, "Buscar", self._buscar).grid(row=1, column=2, padx=6)
        self.info_cuenta = ttk.Label(f, text="Busca la cuenta del cliente.", justify="left",
                                     font="TkFixedFont")
        self.info_cuenta.grid(row=2, column=0, columnspan=3, sticky="w", pady=6)
        ttk.Checkbutton(f, text="Reemitir tarjeta ya emitida", variable=self.v_forzar_reemplazo
                        ).grid(row=3, column=0, columnspan=3, sticky="w")
        self.btn_reemplazo = self._boton(f, "Emitir reemplazo", self._emitir_reemplazo)
        self.btn_reemplazo.grid(row=4, column=0, sticky="w", pady=(8, 0))

    def _pestana_recarga(self):
        f = ttk.Frame(self.pestanas, padding=10)
        self.pestanas.add(f, text="Recargar")
        self.v_monto = tk.StringVar()
        self._campo(f, 0, "Monto (S/):", self.v_monto, 10).bind("<Return>", lambda _: self._recargar())
        self._boton(f, "Recargar", self._recargar).grid(row=1, column=1, sticky="w", pady=(8, 0))

    def _pestana_leer(self):
        f = ttk.Frame(self.pestanas, padding=10)
        self.pestanas.add(f, text="Leer tarjeta")
        ttk.Label(f, text="Muestra lo grabado en la tarjeta y lo que dice el servidor.").pack(anchor="w")
        self._boton(f, "Leer", self._leer).pack(anchor="w", pady=(8, 0))

    # --- Acciones ---

    def _lanzar(self, funcion, *args):
        if self.errores or self.trabajador.ocupado():
            return
        self._habilitar(False)
        self.btn_cancelar.configure(state="normal")
        self._escribir("")
        self.trabajador.lanzar(funcion, *args)

    def _emitir(self):
        try:
            d = validar_emision(self.v_nombre.get(), self.v_dni.get(), self.v_tarifa.get(),
                                self.v_saldo.get())
        except ValueError as e:
            messagebox.showwarning("Datos incompletos", str(e))
            return
        forzar, comprobante = self.v_forzar.get(), self.v_comprobante.get()  # los lee el hilo de Tk
        self._lanzar(lambda: self.trabajador.emitir(**d, forzar=forzar,
                                                    abrir_comprobante=comprobante))

    def _buscar(self):
        try:
            modo, valor = validar_busqueda(self.v_modo.get(), self.v_buscar.get())
        except ValueError as e:
            messagebox.showwarning("Búsqueda", str(e))
            return
        self.cuenta = None
        self.info_cuenta.configure(text="Buscando...")
        self._lanzar(lambda: self.trabajador.buscar_cuenta(modo, valor))

    def _emitir_reemplazo(self):
        if not self.cuenta:
            messagebox.showwarning("Reemplazo", "Primero busca la cuenta del cliente.")
            return
        if not messagebox.askyesno(
                "Emitir reemplazo",
                f"Se emitirá una tarjeta nueva para la cuenta {self.cuenta['id']} "
                f"({self.cuenta.get('nombre', '')}).\n\nLas tarjetas anteriores de la cuenta "
                "quedarán BLOQUEADAS. ¿Continuar?"):
            return
        cuenta, forzar = self.cuenta["id"], self.v_forzar_reemplazo.get()
        self._lanzar(lambda: self.trabajador.emitir(cuenta=cuenta, forzar=forzar,
                                                    abrir_comprobante=True))

    def _recargar(self):
        try:
            monto = validar_monto(self.v_monto.get())
        except ValueError as e:
            messagebox.showwarning("Recarga", str(e))
            return
        self._lanzar(lambda: self.trabajador.recargar(monto))

    def _leer(self):
        self._lanzar(self.trabajador.leer)

    # --- Mensajes del trabajador ---

    def _sondear(self):
        try:
            while True:
                self._atender(self.cola.get_nowait())
        except queue.Empty:
            pass
        self.raiz.after(100, self._sondear)

    def _atender(self, msg):
        tipo = msg[0]
        if tipo == "estado":
            self.estado.set(msg[1])
        elif tipo == "log":
            self._escribir(msg[1], "log")
        elif tipo == "critico":
            self.btn_cancelar.configure(state="disabled")
        elif tipo == "fin":
            r = msg[1]
            for i, linea in enumerate(r.lineas):
                if linea.startswith("[!]") or (i == 0 and r.aviso):
                    self._escribir(linea, "aviso")
                else:
                    self._escribir(linea, "ok" if i == 0 else None)
            if r.datos is not None:
                self.cuenta = r.datos
                self.info_cuenta.configure(text="\n".join(r.lineas))
            if r.limpiar:
                self._limpiar_formulario(r.limpiar)
            self._terminar("Listo" if not r.aviso else "Terminado con avisos")
        elif tipo == "error":
            self._escribir(msg[1], "error")
            if self.cuenta is None:
                self.info_cuenta.configure(text="Busca la cuenta del cliente.")
            self._terminar("Error")
        elif tipo == "cancelado":
            self._escribir("Operación cancelada.", "aviso")
            self._terminar("Cancelado")

    def _terminar(self, estado):
        self.estado.set(estado)
        self.btn_cancelar.configure(state="disabled")
        self._habilitar(not self.errores)

    def _habilitar(self, si):
        for b in self.botones:
            b.configure(state="normal" if si else "disabled")

    def _limpiar_formulario(self, cual):
        if cual == "emitir":
            for v in (self.v_nombre, self.v_dni, self.v_saldo):
                v.set("")
            self.v_forzar.set(False)
        elif cual == "reemplazo":
            self.cuenta = None
            self.v_buscar.set("")
            self.v_forzar_reemplazo.set(False)
            self.info_cuenta.configure(text="Busca la cuenta del cliente.")
        elif cual == "recarga":
            self.v_monto.set("")

    def _escribir(self, texto, etiqueta=None):
        self.texto.configure(state="normal")
        self.texto.insert("end", texto + "\n", etiqueta or ())
        self.texto.see("end")
        self.texto.configure(state="disabled")

    def _limpiar(self):
        self.texto.configure(state="normal")
        self.texto.delete("1.0", "end")
        self.texto.configure(state="disabled")

    def _cerrar(self):
        if self.trabajador.ocupado() and not messagebox.askyesno(
                "Operación en curso", "Hay una operación en curso. ¿Cerrar de todas formas?"):
            return
        self.raiz.destroy()


def main():
    raiz = tk.Tk()
    Ventana(raiz)
    raiz.mainloop()


if __name__ == "__main__":
    main()
