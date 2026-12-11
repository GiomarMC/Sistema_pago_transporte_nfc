// Última operación vista de cada tarjeta (detecta copias restauradas y viajes repetidos).
//
// Antes era /ultima_op.txt, que se reescribía ENTERO en cada viaje (abrir y truncar un archivo cuesta decenas de ms en
// la microSD). Ahora es un archivo de registros de 8 bytes (id de tarjeta, operación; little endian) que se queda
// abierto: una tarjeta nueva añade un registro al final y una conocida sobrescribe el suyo en su sitio, así que cada
// viaje cuesta una escritura de un bloque (como un evento de eventos.bin). 488 es múltiplo de 8: un registro nunca
// queda partido entre dos bloques de la capa cifrada. El /ultima_op.txt de versiones anteriores se importa y se borra.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <map>
#include <memory>

#include "Archivos.h"

class UltimasOperaciones {
 public:
  static constexpr const char *ARCHIVO = "/ultima_op.bin", *TEXTO = "/ultima_op.txt";
  static constexpr size_t TAM_REGISTRO = 8;

  explicit UltimasOperaciones(SistemaArchivos &fs) : fs_(fs) {}

  // Lee el archivo (e importa el texto viejo, si lo hay). Sin archivo arranca vacío.
  bool iniciar();
  uint32_t de(uint32_t idTarjeta) const;
  // Anota la operación en la RAM y la guarda. false si no se pudo guardar (en la RAM queda anotada igual)
  bool fijar(uint32_t idTarjeta, uint32_t operacion);
  // Cierra el archivo (antes de desmontar la microSD); el siguiente fijar() lo vuelve a abrir
  void soltar() { abierto_.reset(); }
  size_t cantidad() const { return mapa_.size(); }

 private:
  struct Dato {
    uint32_t operacion;
    uint32_t ranura;
  };
  bool abrir();
  bool poner(uint32_t idTarjeta, uint32_t operacion, bool vaciar);
  void importarTexto();

  SistemaArchivos &fs_;
  std::map<uint32_t, Dato> mapa_;
  std::unique_ptr<Archivo> abierto_;
  size_t ranuras_ = 0;  // registros que ya tiene el archivo
};
