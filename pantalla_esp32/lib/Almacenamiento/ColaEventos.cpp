#include "ColaEventos.h"

#include <string.h>

namespace {
constexpr size_t TAM = sp::TAM_EVENTO;
}  // namespace

bool ColaEventos::iniciar() {
  abierto_.reset();
  // Resto de una compactación interrumpida
  if (fs_.existe(TEMPORAL)) {
    if (fs_.existe(ARCHIVO)) {
      fs_.borrar(TEMPORAL);
    } else if (!fs_.renombrar(TEMPORAL, ARCHIVO)) {
      return false;
    }
  }

  if (!asegurarAbierto()) return false;  // lo crea vacío si es la primera vez
  const size_t bytes = abierto_->tamano();
  tamanoVerificado_ = true;
  cantidad_ = bytes / TAM;
  if (bytes % TAM != 0) {
    // Un corte a mitad de una escritura: se quedan solo los registros enteros
    avisar("eventos.bin: se encontro un registro incompleto y se descarta");
    if (!reescribir(0, cantidad_)) return false;
  }

  const uint32_t siguienteGuardado = estado_.estado().siguienteId;
  uint32_t ultimoEnArchivo = 0;
  if (cantidad_ > 0) {
    sp::Evento primero, ultimo;
    if (!leerRegistro(0, primero) || !leerRegistro(cantidad_ - 1, ultimo)) return false;
    primerId_ = primero.idEvento;
    ultimoEnArchivo = ultimo.idEvento;
    if (ultimoEnArchivo - primerId_ + 1 != cantidad_) avisar("eventos.bin: los ids no son consecutivos");
  }
  // Con el archivo vacío (todo compactado) los ids siguen desde lo guardado en el estado
  ultimoId_ = ultimoEnArchivo;
  if (siguienteGuardado > 0 && siguienteGuardado - 1 > ultimoId_) ultimoId_ = siguienteGuardado - 1;
  // Si el servidor confirmó de más y se cortó la luz antes de guardar siguiente_id, el acuse también marca los ids
  const uint32_t acusado = estado_.estado().hastaAcusado;
  if (acusado > ultimoId_) ultimoId_ = acusado;
  if (cantidad_ == 0) primerId_ = ultimoId_ + 1;
  // Si se cortó la luz tras guardar un acuse (o tras guardar siguiente_id y antes de truncar), la compactación
  // sigue pendiente
  compactarPendiente_ = hayQueVaciar() || hayQueReescribir();
  return true;
}

bool ColaEventos::asegurarAbierto() {
  if (abierto_) return true;
  tamanoVerificado_ = false;
  if (!fs_.existe(ARCHIVO)) {
    // Sin archivo: o falló un renombrado (el temporal está completo) o es la primera vez
    if (!(fs_.existe(TEMPORAL) && fs_.renombrar(TEMPORAL, ARCHIVO))) {
      auto crear = fs_.abrir(ARCHIVO, Modo::ABRIR);  // EDITAR exige que exista
      if (!crear) return false;
    }
  }
  abierto_ = fs_.abrir(ARCHIVO, Modo::EDITAR);
  return abierto_ != nullptr;
}

bool ColaEventos::alVaciar() const { return estado_.estado().hastaAcusado >= ultimoId_; }

bool ColaEventos::sobraLaMitad() const {
  const uint32_t acusado = estado_.estado().hastaAcusado;
  const uint32_t confirmados = acusado >= ultimoId_ ? cantidad_ : (acusado >= primerId_ ? acusado - primerId_ + 1 : 0);
  return cantidad_ > 0 && confirmados * 2 > cantidad_;
}

bool ColaEventos::hayHueco() const { return cantidad_ > 0 && ultimoId_ != primerId_ + cantidad_ - 1; }

bool ColaEventos::hayQueVaciar() const {
  if (!alVaciar()) return false;
  if (cantidad_ >= umbralVaciar_ || hayHueco()) return true;
  // Sin registros pero con el siguiente id sin guardar (el servidor confirmó de más)
  return cantidad_ == 0 && estado_.estado().siguienteId != ultimoId_ + 1;
}

bool ColaEventos::hayQueReescribir() const { return cantidad_ >= limiteReescribir_ && sobraLaMitad(); }

bool ColaEventos::leerRegistro(size_t indice, sp::Evento &e) {
  if (!asegurarAbierto()) return false;
  uint8_t r[TAM];
  if (!abierto_->leerEn(indice * TAM, r, TAM)) {
    abierto_.reset();  // se reabre en la siguiente llamada
    return false;
  }
  return sp::eventoDeBytes(r, e);
}

bool ColaEventos::agregar(sp::Evento &e) {
  e.idEvento = ultimoId_ + 1;
  uint8_t r[TAM];
  if (sp::eventoABytes(e, r) == 0) return false;

  if (!asegurarAbierto()) return false;
  // El servidor confirmó de más y el vaciado sigue pendiente: los registros del archivo ya están confirmados (si no
  // lo están, el hueco es de otra causa y no se borra nada) y el nuevo no sería consecutivo con ellos.
  // siguiente_id se guarda ANTES de truncar para no reutilizar ids.
  if (hayHueco() && alVaciar()) {
    if (!estado_.fijarSiguienteId(ultimoId_ + 1) || !truncar()) return false;
  }
  if (!tamanoVerificado_) {
    const size_t tam = abierto_->tamano();
    if (tam > (cantidad_ + 1) * TAM) {
      // Sobra más que un registro a medias (una escritura anterior falló): se quita antes de seguir, para que
      // los registros no queden desalineados
      if (!reescribir(0, cantidad_) || !asegurarAbierto()) return false;
    } else if (tam < cantidad_ * TAM) {
      abierto_.reset();
      return false;
    }
    tamanoVerificado_ = true;
  }
  // Escribir en cantidad_*TAM sobrescribe también un resto parcial de una escritura que falló
  if (!abierto_->escribirEn(cantidad_ * TAM, r, TAM) || !abierto_->vaciar()) {  // sin esto no se da el cobro por hecho
    abierto_.reset();
    return false;
  }

  if (cantidad_ == 0) primerId_ = e.idEvento;
  ultimoId_ = e.idEvento;
  cantidad_++;
  compactarPendiente_ = hayQueVaciar() || hayQueReescribir();
  return true;
}

size_t ColaEventos::leerDesde(uint32_t desdeId, sp::Evento *salida, size_t max) {
  if (cantidad_ == 0 || max == 0) return 0;
  const uint32_t primero = desdeId + 1 > primerId_ ? desdeId + 1 : primerId_;
  if (primero > ultimoId_) return 0;
  if (!asegurarAbierto()) return 0;
  size_t n = 0;
  for (uint32_t id = primero; id <= ultimoId_ && n < max; id++) {
    uint8_t r[TAM];
    if (!abierto_->leerEn(size_t(id - primerId_) * TAM, r, TAM)) {
      abierto_.reset();
      break;
    }
    if (!sp::eventoDeBytes(r, salida[n])) break;
    n++;
  }
  return n;
}

bool ColaEventos::acusarHasta(uint32_t id, bool compactarAhora) {
  if (id <= estado_.estado().hastaAcusado) return true;
  if (!estado_.fijarHastaAcusado(id)) return false;
  // El servidor confirma más de lo que hay aquí (p. ej. se perdió la tarjeta y se empezó de cero):
  // los ids nuevos siguen desde ahí, o el servidor los tomaría por repetidos y los descartaría. Eso fuerza vaciar
  // (hayHueco / siguiente_id sin guardar) aunque no se llegue al umbral.
  if (id > ultimoId_) ultimoId_ = id;
  if (!hayQueVaciar() && !hayQueReescribir()) return true;
  if (!compactarAhora) {
    compactarPendiente_ = true;
    return true;
  }
  return compactar();
}

bool ColaEventos::compactar() {
  if (!compactarAhora()) return false;
  compactarPendiente_ = false;
  return true;
}

bool ColaEventos::compactarPaso() {
  if (!compactarPendiente_) return true;
  // Si se va a vaciar el archivo, el siguiente id se guarda ANTES (paso 1) y luego se trunca (paso 2; guardar el id
  // otra vez no escribe nada porque no cambió). Si se reescribe, un solo paso.
  if (hayQueVaciar() && estado_.estado().siguienteId != ultimoId_ + 1) return estado_.fijarSiguienteId(ultimoId_ + 1);
  return compactar();
}

bool ColaEventos::compactarAhora() {
  const bool vaciar = hayQueVaciar();
  if (!vaciar && !hayQueReescribir()) return true;
  // Si se vacía el archivo, los ids siguen desde lo guardado: se guarda ANTES de quitar los registros. Si quedan
  // registros, el último dice por dónde van los ids y no hace falta escribir el estado (~0,7 s en la microSD real)
  if (alVaciar() && !estado_.fijarSiguienteId(ultimoId_ + 1)) return false;
  if (vaciar) {
    if (cantidad_ == 0) return true;  // solo faltaba guardar siguiente_id
    if (!truncar()) return false;
  } else {
    const uint32_t acusado = estado_.estado().hastaAcusado;
    size_t desde = 0;
    if (acusado >= ultimoId_) desde = cantidad_;
    else if (acusado >= primerId_) desde = acusado - primerId_ + 1;
    if (desde == 0) return true;
    if (!reescribir(desde, cantidad_)) return false;
  }
  compactaciones_++;
  return true;
}

// Vacía el archivo sin temporal ni renombrar. Un corte durante el truncado deja los registros enteros (todos
// confirmados, se vuelve a intentar al arrancar) o el archivo vacío: iniciar() recupera los dos casos.
bool ColaEventos::truncar() {
  abierto_.reset();
  {
    auto a = fs_.abrir(ARCHIVO, Modo::NUEVO);  // lo vacía
    if (!a || !a->vaciar()) return false;
  }
  cantidad_ = 0;
  primerId_ = ultimoId_ + 1;
  return asegurarAbierto();
}

// Escribe en /eventos.tmp los registros [desde, hasta) y lo deja como /eventos.bin. Un corte en
// cualquier punto se recupera en iniciar(): mientras /eventos.bin exista el original está entero,
// y si ya se borró, el temporal está completo porque se vació antes de borrar nada.
bool ColaEventos::reescribir(size_t desde, size_t hasta) {
  if (!asegurarAbierto()) return false;
  {
    auto destino = fs_.abrir(TEMPORAL, Modo::NUEVO);
    if (!destino) return false;
    uint8_t trozo[16 * TAM];
    for (size_t i = desde; i < hasta;) {
      const size_t n = hasta - i < 16 ? hasta - i : 16;
      if (!abierto_->leerEn(i * TAM, trozo, n * TAM) || !destino->agregar(trozo, n * TAM)) return false;
      i += n;
    }
    if (!destino->vaciar()) return false;
  }
  abierto_.reset();  // se suelta antes de borrar y renombrar
  if (!fs_.borrar(ARCHIVO) || !fs_.renombrar(TEMPORAL, ARCHIVO)) return false;

  cantidad_ = hasta - desde;
  if (cantidad_ > 0) {
    sp::Evento primero;
    if (!leerRegistro(0, primero)) return false;
    primerId_ = primero.idEvento;
  } else {
    primerId_ = ultimoId_ + 1;
  }
  return asegurarAbierto();
}
