// Controlador de la NTAG 424 DNA para el validador (M1-07, #41).
// Traducción exacta de transporte/tarjeta/ntag424.py (clases NTAG424 y Tarjeta424), con la mensajería segura de
// Ev2.h (transporte/tarjeta/ev2.py) y las APDU de transporte/tarjeta/apdu424.py. Cumple el contrato C3
// (TarjetaFisica). Las pruebas reproducen las trazas de docs/contratos/vectores_424.json byte a byte.
//
// Ntag424 envía los comandos con AuthenticateEV2First y los modos PLAIN, MAC y FULL por un CanalApdu inyectable
// (en la placa, el LectorPN532). Tarjeta424 lo adapta a TarjetaFisica: el área de 72 B está en el archivo 03
// (CommMode.Full), con lectura con K1 y escritura con K2. K1 y K2 llegan ya diversificadas (Claves424.h).
//
// Sin memoria dinámica, sin STL, sin excepciones y sin depender de la ESP32 (el azar se inyecta). Pila: cada llamada
// pública usa unos 0,8 KB como máximo (APDU 80 B + respuesta 95 B + el CMAC); ver el informe de #41.
#pragma once
#include <stddef.h>
#include <stdint.h>

#if defined(ESP_PLATFORM)
#include <esp_system.h>  // esp_fill_random
#endif

#include "CanalApdu.h"
#include "Ev2.h"
#include "TarjetaFisica.h"

namespace tt {

// Origen del RndA de la autenticación. En la placa, FuenteAzarEsp32 (esp_fill_random); en las pruebas, uno que
// entrega los RndA grabados del escenario.
class FuenteAzar {
 public:
  virtual ~FuenteAzar() = default;
  virtual void rellenar(uint8_t *destino, size_t n) = 0;
};

#if defined(ESP_PLATFORM)
// RNG de hardware de la ESP32 (aleatorio de verdad con la radio activa; el validador usa WiFi/ESP-NOW)
class FuenteAzarEsp32 : public FuenteAzar {
 public:
  void rellenar(uint8_t *destino, size_t n) override { esp_fill_random(destino, n); }
};
#endif

// Límites del canal (los de LectorPN532::MAX_APDU y su respuesta: 95 B de datos + SW cabe en el búfer). Se repiten
// aquí para no incluir LectorPN532.h (necesita Arduino); si cambian allí, cambian aquí.
constexpr size_t MAX_APDU_424 = 80;
constexpr size_t MAX_RESPUESTA_424 = 95;

class Ntag424 {
 public:
  enum class Modo : uint8_t { PLAIN, MAC, FULL };

  Ntag424(CanalApdu &canal, FuenteAzar &azar) : canal_(canal), azar_(azar) {}
  ~Ntag424() { olvidarSesion(); }
  Ntag424(const Ntag424 &) = delete;
  Ntag424 &operator=(const Ntag424 &) = delete;

  // ISOSelectFile de la aplicación NDEF (DS §10.9.1). Cierra la sesión.
  ErrorTarjeta seleccionar();
  // AuthenticateEV2First con la clave `numero` (DS §9.1.5). AUTENTICACION_RECHAZADA si la tarjeta no acepta la
  // clave o responde con tamaños inválidos; TARJETA_AJENA si la acepta pero RndA no coincide.
  ErrorTarjeta autenticar(uint8_t numero, const uint8_t clave[ev2::TAM_CLAVE]);
  // Comando nativo con el modo de mensajería indicado. `resp`/`lenResp`: capacidad de entrada y longitud de
  // salida de los datos ya comprobados (MAC) y descifrados (FULL); RESPUESTA_INVALIDA si no caben (la sesión sigue
  // abierta: la tarjeta respondió bien). `resp` = nullptr descarta los datos.
  ErrorTarjeta comando(uint8_t ins, const uint8_t *cabecera, size_t lenCabecera, const uint8_t *datos,
                       size_t lenDatos, Modo modo, uint8_t *resp, size_t &lenResp);
  // ReadData (DS §10.8.1): exactamente `longitud` bytes en `salida` (RESPUESTA_INVALIDA si llegan otros)
  ErrorTarjeta leerDatos(uint8_t archivo, uint32_t offset, uint32_t longitud, Modo modo, uint8_t *salida);
  // WriteData de una sola trama (DS §10.8.2): atómico hasta 128 B; aquí cabe lo que quepa en una APDU de 80 B
  ErrorTarjeta escribirDatos(uint8_t archivo, uint32_t offset, const uint8_t *datos, size_t len, Modo modo);

  // Pierde la sesión y borra sus claves
  void olvidarSesion();
  // Número de la clave con que se autenticó la sesión abierta, o -1 si no hay
  int claveSesion() const { return haySesion_ ? claveSesion_ : -1; }
  uint16_t ultimoSw() const { return ultimoSw_; }

 private:
  // Envía y separa el SW. SIN_RESPUESTA / RESPUESTA_INVALIDA pierden la sesión. `lenDatos` excluye el SW.
  ErrorTarjeta enviar(const uint8_t *apdu, size_t lenApdu, uint8_t *resp, size_t &lenDatos, uint16_t &sw);
  ErrorTarjeta fallar(ErrorTarjeta e);  // pierde la sesión y devuelve `e`

  CanalApdu &canal_;
  FuenteAzar &azar_;
  ev2::Sesion sesion_ = {};
  bool haySesion_ = false;
  int claveSesion_ = 0;
  uint16_t ultimoSw_ = 0;
};

// NTAG 424 DNA como TarjetaFisica (contrato C3). autenticar() abre la sesión con K1 (lectura); la primera
// escritura la cambia por una con K2, que lee y escribe (ReadWrite = K2).
class Tarjeta424 : public TarjetaFisica {
 public:
  // Copia el UID (7 B) y las claves (16 B cada una); las borra en el destructor.
  Tarjeta424(CanalApdu &canal, const uint8_t uid[7], const uint8_t k1[ev2::TAM_CLAVE],
             const uint8_t k2[ev2::TAM_CLAVE], FuenteAzar &azar);
  ~Tarjeta424() override;
  Tarjeta424(const Tarjeta424 &) = delete;
  Tarjeta424 &operator=(const Tarjeta424 &) = delete;

  const uint8_t *uid() const override { return uid_; }
  size_t lenUid() const override { return sizeof(uid_); }
  ErrorTarjeta autenticar() override;
  ErrorTarjeta leerArea(uint8_t salida[TAM_AREA_TARJETA]) override;
  ErrorTarjeta escribirCabecera(const uint8_t *datos, size_t len) override;
  ErrorTarjeta escribirRegistro(int indice, const uint8_t *datos, size_t len) override;
  bool contador(uint32_t &valor) override;
  ErrorTarjeta reiniciarSesion() override;
  uint16_t ultimoSw() const override { return chip_.ultimoSw(); }

 private:
  ErrorTarjeta paraEscribir();  // asegura una sesión con K2; el error de la reautenticación se propaga tal cual

  Ntag424 chip_;
  uint8_t uid_[7];
  uint8_t k1_[ev2::TAM_CLAVE];
  uint8_t k2_[ev2::TAM_CLAVE];
};

}  // namespace tt
