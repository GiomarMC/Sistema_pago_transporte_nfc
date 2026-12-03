// Canal de APDU ISO 7816 hacia una tarjeta ISO 14443-4 (M1-07, #41): lo que el controlador de la NTAG 424 DNA
// necesita del lector. LectorNFC lo implementa (LectorPN532::transmitir) y las pruebas lo sustituyen por un canal
// falso que reproduce las trazas grabadas del simulador, así que el controlador no depende de ningún lector.
//
// Sin dependencias (ni Arduino ni mbedtls): compila igual en el ordenador y en la placa.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace tt {

class CanalApdu {
 public:
  virtual ~CanalApdu() = default;

  // Envía `apdu` y deja en `resp` los datos + SW1 SW2 de la tarjeta. `lenResp` entra con la capacidad de `resp` y
  // sale con la longitud recibida. false si no hay respuesta (tarjeta retirada, trama que no cabe, lector sin
  // soporte): el controlador lo trata como SIN_RESPUESTA y pierde la sesión.
  virtual bool transmitir(const uint8_t *apdu, size_t lenApdu, uint8_t *resp, size_t &lenResp) = 0;
};

}  // namespace tt
