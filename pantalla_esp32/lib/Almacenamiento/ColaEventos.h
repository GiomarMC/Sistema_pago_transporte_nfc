// Cola de eventos del validador en /eventos.bin (M3-01).
//
// Registros de 64 B (la forma de C1 5.3, la misma que va en los paquetes EVENTOS), con ids
// consecutivos, que solo se agregan al final. Un viaje se da por cobrado cuando agregar()
// devuelve true, y para entonces el registro ya está vaciado (flush) a la microSD: un corte de
// energía después no lo pierde.
//
// Al arrancar (iniciar()):
//   - un /eventos.tmp que sobra es de una compactación interrumpida: si /eventos.bin sigue
//     existiendo se tira (el original está entero); si no, el original ya se había borrado y
//     el temporal estaba completo, así que pasa a ser /eventos.bin;
//   - un registro incompleto al final (corte a mitad de una escritura) se quita y se avisa.
//
// /eventos.bin queda abierto de forma permanente (un solo handle en Modo::EDITAR): en la microSD lo caro es abrir
// y tocar el directorio, y escribir en su sitio con el archivo ya abierto cuesta ~10 ms (#129). agregar() escribe
// el registro en cantidad_*64 y vacía; leerDesde() lee por el mismo handle. Si una operación falla el handle se
// suelta y se reabre en la siguiente llamada (así una microSD que se vuelve a montar no deja un handle muerto).
// Antes de borrar, renombrar o vaciar el archivo (NUEVO) el handle se suelta.
//
// Compactación (ya NO tras cada acuse: costaba 251 ms en el loop):
//   - vaciar: cuando todo está confirmado y hay al menos umbralVaciar registros (256 = 16 KB) se guarda
//     siguiente_id (paso 1) y se trunca el archivo a 0 (paso 2). Sin temporal ni renombrar. También se vacía,
//     sin esperar al umbral, si el servidor confirmó más de lo que había (los ids siguientes dependen de ello).
//     Un corte entre los pasos: tras el 1 quedan los registros (todos confirmados, con siguiente_id ya guardado)
//     y iniciar() vuelve a pedir el vaciado; tras el 2 el archivo está vacío y iniciar() toma los ids de
//     siguiente_id. En ningún caso se repite un id ni se pierde un registro sin confirmar.
//   - reescribir: red de seguridad para atascos largos sin conexión: con al menos limiteReescribir registros
//     (2048 = 128 KB) y más de la mitad confirmados se reescribe el archivo sin ellos, por un archivo temporal
//     que luego se renombra.
//
// Los ids siguen sin saltos aunque el archivo se vacíe del todo: el siguiente id sale del
// último registro y de EstadoPersistente (que se actualiza antes de compactar).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <memory>

#include <ProtocoloSP.h>

#include "Archivos.h"
#include "EstadoPersistente.h"

class ColaEventos {
 public:
  using Incidencia = void (*)(const char *texto);
  static constexpr const char *ARCHIVO = "/eventos.bin", *TEMPORAL = "/eventos.tmp";

  static constexpr size_t UMBRAL_VACIAR = 256, LIMITE_REESCRIBIR = 2048;  // en registros (los tests usan menores)

  ColaEventos(SistemaArchivos &fs, EstadoPersistente &estado, Incidencia incidencia = nullptr,
              size_t umbralVaciar = UMBRAL_VACIAR, size_t limiteReescribir = LIMITE_REESCRIBIR)
      : fs_(fs), estado_(estado), incidencia_(incidencia), umbralVaciar_(umbralVaciar),
        limiteReescribir_(limiteReescribir) {}

  // Recupera la cola de lo que haya en disco. false si no se pudo leer el archivo.
  bool iniciar();

  // Guarda un evento nuevo con el siguiente id (se escribe en e.idEvento). Solo devuelve
  // true cuando ya está en la microSD vaciado.
  bool agregar(sp::Evento &e);

  uint32_t ultimoId() const { return ultimoId_; }
  uint32_t siguienteId() const { return ultimoId_ + 1; }
  // Los eventos que el servidor aún no ha confirmado
  uint32_t pendientes() const {
    const uint32_t acusado = estado_.estado().hastaAcusado;
    return ultimoId_ > acusado ? ultimoId_ - acusado : 0;
  }
  uint32_t ultimoAcusado() const { return estado_.estado().hastaAcusado; }

  // Copia hasta `max` eventos con id MAYOR que `desdeId`, en orden. Devuelve cuántos.
  size_t leerDesde(uint32_t desdeId, sp::Evento *salida, size_t max);

  // El servidor confirmó hasta este id: se guarda y, si toca vaciar o reescribir (ver arriba), se compacta. Con
  // compactarAhora = false solo se guarda el acuse (una escritura del estado) y la compactación queda pendiente
  // (compactacionPendiente()): se hace luego, en dos pasos, con compactarPaso(). Compactar todo junto cuesta ~2 s en
  // la microSD real.
  bool acusarHasta(uint32_t id, bool compactarAhora = true);
  bool compactar();
  bool compactacionPendiente() const { return compactarPendiente_; }
  // Un paso de la compactación pendiente (una operación sobre la microSD): primero se guarda siguiente_id, luego se
  // trunca el archivo (o se reescribe sin los confirmados). Llamar mientras compactacionPendiente(). false si falló.
  bool compactarPaso();

  // Suelta /eventos.bin (antes de desmontar la microSD); la siguiente operación lo reabre
  void soltar() { abierto_.reset(); }

  size_t registros() const { return cantidad_; }
  uint32_t compactaciones() const { return compactaciones_; }

 private:
  bool compactarAhora();
  bool alVaciar() const;      // la compactación quitaría todos los registros
  bool sobraLaMitad() const;  // los confirmados ya son más de la mitad de los registros del archivo
  bool hayHueco() const;      // los ids del archivo no llegan hasta ultimoId_ (el servidor confirmó de más)
  bool hayQueVaciar() const;
  bool hayQueReescribir() const;
  bool truncar();             // deja /eventos.bin vacío (el siguiente_id ya debe estar guardado)
  bool asegurarAbierto();     // abre el handle permanente si no lo está (crea el archivo si falta)
  bool reescribir(size_t desdeIndice, size_t hastaIndice);  // conserva los registros [desde, hasta)
  bool leerRegistro(size_t indice, sp::Evento &e);
  void avisar(const char *texto) const {
    if (incidencia_) incidencia_(texto);
  }

  SistemaArchivos &fs_;
  EstadoPersistente &estado_;
  Incidencia incidencia_;
  size_t umbralVaciar_, limiteReescribir_;
  uint32_t primerId_ = 1, ultimoId_ = 0;  // ids del primer y último registro del archivo
  size_t cantidad_ = 0;
  uint32_t compactaciones_ = 0;
  bool compactarPendiente_ = false;
  bool tamanoVerificado_ = false;  // tras abrir, el tamaño se comprueba una vez en agregar()
  std::unique_ptr<Archivo> abierto_;  // el último miembro: se suelta antes que fs_
};
