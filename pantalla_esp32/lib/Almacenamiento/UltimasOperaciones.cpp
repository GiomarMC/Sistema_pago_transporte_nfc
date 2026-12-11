#include "UltimasOperaciones.h"

#include <string.h>

namespace {

void pon32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = v >> (8 * i);
}
uint32_t lee32(const uint8_t *p) {
  return p[0] | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

}  // namespace

uint32_t UltimasOperaciones::de(uint32_t idTarjeta) const {
  const auto it = mapa_.find(idTarjeta);
  return it == mapa_.end() ? 0 : it->second.operacion;
}

bool UltimasOperaciones::abrir() {
  if (abierto_) return true;
  if (!fs_.existe(ARCHIVO)) {
    auto crear = fs_.abrir(ARCHIVO, Modo::ABRIR);  // EDITAR exige que exista
    if (!crear) return false;
  }
  abierto_ = fs_.abrir(ARCHIVO, Modo::EDITAR);
  return abierto_ != nullptr;
}

bool UltimasOperaciones::iniciar() {
  abierto_.reset();
  mapa_.clear();
  ranuras_ = 0;
  if (fs_.existe(ARCHIVO)) {
    auto a = fs_.abrir(ARCHIVO, Modo::LECTURA);
    if (a) {
      const size_t total = a->tamano() / TAM_REGISTRO;
      uint8_t trozo[64 * TAM_REGISTRO];
      for (size_t i = 0; i < total;) {
        const size_t n = total - i < 64 ? total - i : 64;
        if (!a->leerEn(i * TAM_REGISTRO, trozo, n * TAM_REGISTRO)) break;
        for (size_t k = 0; k < n; k++, i++) {
          const uint32_t id = lee32(trozo + k * TAM_REGISTRO), op = lee32(trozo + k * TAM_REGISTRO + 4);
          if (op != 0) mapa_[id] = {op, static_cast<uint32_t>(i)};
        }
      }
      ranuras_ = total;
    }
  }
  if (fs_.existe(TEXTO)) importarTexto();
  return true;
}

bool UltimasOperaciones::poner(uint32_t idTarjeta, uint32_t operacion, bool vaciar) {
  auto it = mapa_.find(idTarjeta);
  size_t ranura;
  if (it == mapa_.end()) {
    ranura = ranuras_++;
    mapa_[idTarjeta] = {operacion, static_cast<uint32_t>(ranura)};
  } else {
    ranura = it->second.ranura;
    it->second.operacion = operacion;
  }
  uint8_t r[TAM_REGISTRO];
  pon32(r, idTarjeta);
  pon32(r + 4, operacion);
  if (!abrir() || !abierto_->escribirEn(ranura * TAM_REGISTRO, r, sizeof(r)) || (vaciar && !abierto_->vaciar())) {
    abierto_.reset();  // se vuelve a abrir en el próximo guardado
    return false;
  }
  return true;
}

bool UltimasOperaciones::fijar(uint32_t idTarjeta, uint32_t operacion) { return poner(idTarjeta, operacion, true); }

// "id operación" por línea. Se guarda todo y se vacía una sola vez; el texto se borra al final (si un corte llega antes,
// al arrancar se importa otra vez, sin cambiar nada: solo cuentan las operaciones mayores)
void UltimasOperaciones::importarTexto() {
  bool bien = true;
  {
    auto t = fs_.abrir(TEXTO, Modo::LECTURA);
    if (!t) return;
    const size_t total = t->tamano();
    uint8_t trozo[256];
    uint32_t num[2] = {0, 0};
    int campo = 0;
    bool hayDigito = false;
    auto cerrarLinea = [&]() {
      if (campo == 1 && hayDigito && num[1] > de(num[0])) bien = poner(num[0], num[1], false) && bien;
      num[0] = num[1] = 0;
      campo = 0;
      hayDigito = false;
    };
    for (size_t pos = 0; pos < total && bien; pos += sizeof(trozo)) {
      const size_t n = total - pos < sizeof(trozo) ? total - pos : sizeof(trozo);
      if (!t->leerEn(pos, trozo, n)) {
        bien = false;
        break;
      }
      for (size_t i = 0; i < n; i++) {
        const uint8_t c = trozo[i];
        if (c >= '0' && c <= '9') {
          num[campo] = num[campo] * 10 + (c - '0');
          hayDigito = true;
        } else if (c == ' ' && campo == 0 && hayDigito) {
          campo = 1;
          hayDigito = false;
        } else if (c == '\n') {
          cerrarLinea();
        }
      }
    }
    cerrarLinea();
  }
  if (bien && abierto_ && !abierto_->vaciar()) bien = false;
  if (bien) fs_.borrar(TEXTO);
}
